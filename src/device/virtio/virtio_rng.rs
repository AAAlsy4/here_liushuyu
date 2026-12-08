use std::{
    slice,
    sync::{
        Arc,
        atomic::{AtomicU8, Ordering},
    },
};

use log::{error, info};
use rand::RngCore;
use tokio::sync::{mpsc, watch};

use crate::{
    device::virtio::{
        config::{VIRTQUEUE_MAX_SIZE, VirtIOFeatureSet, virtio_reserved_feature},
        virtio_device::VirtIODeviceTrait,
        virtio_mmio::{VIRTIO_DEVICE_ID_RNG, VirtIODeviceStatus},
        virtio_queue::{VirtQueue, VirtQueueCompletion, VirtQueueDesc},
    },
    task_spawner::{DeviceTask, TaskSpawner},
};

/*
 * ch5：VirtIO-RNG 的宿主侧设备模型。
 *
 * 一次请求跨越两个执行上下文：
 *   guest/MMIO 线程：解析 avail ring 和 descriptor 链，取得 guest 物理地址；
 *   device worker 线程：向这些地址写随机字节，发布 used ring 并置位 ISR。
 *
 * 队列只保存 descriptor 的物理地址，RngRamBuffer 才是异步 worker 真正要写
 * 的 guest RAM 区间。完成通知必须遵循“数据 -> used ring -> ISR -> PLIC”的
 * 发布顺序，否则 guest 可能在随机数据可见之前就观察到中断。
 */

const VIRTIO_RNG_TASK_CAPACITY: usize = VIRTQUEUE_MAX_SIZE as usize;

#[derive(Clone, Copy)]
/// 一个从 writable descriptor 解析出的 guest RAM 区间。
///
/// guest 物理地址在分页后可能不连续，所以 descriptor 链会拆成多个 buffer；
/// worker 对所有区间依次填充，而不是假设它们是一块连续内存。
struct RngRamBuffer {
    addr: usize,
    len: usize,
}

struct VirtIORngRequest {
    /* used_len 是整条 descriptor 链成功写入的字节总数。 */
    buffers: Vec<RngRamBuffer>,
    used_len: u32,
    completion: VirtQueueCompletion,
    isr: Arc<AtomicU8>,
}

enum VirtIORngAsyncTask {
    Fill(VirtIORngRequest),
    /// 复位屏障：worker 是 FIFO，标记之前的 Fill 都完成后才回送 ack。
    DrainBarrier(std::sync::mpsc::SyncSender<()>),
}

/// 在独立设备线程中填充 guest 缓冲区，避免主机 CSPRNG 阻塞模拟器 CPU 线程。
pub(super) struct VirtIORngAsyncWorker {
    receiver: mpsc::Receiver<VirtIORngAsyncTask>,
}

impl DeviceTask for VirtIORngAsyncWorker {
    async fn run(mut self, mut cancel: watch::Receiver<bool>) {
        loop {
            /* select! 同时等待任务和取消信号，保证设备关闭时 worker 可退出。 */
            let task = tokio::select! {
                _ = cancel.changed() => return,
                task = self.receiver.recv() => match task {
                    Some(task) => task,
                    None => return,
                },
            };

            self.run_task(task);
            if *cancel.borrow() {
                return;
            }
        }
    }
}

impl VirtIORngAsyncWorker {
    fn new(receiver: mpsc::Receiver<VirtIORngAsyncTask>) -> Self {
        Self { receiver }
    }

    fn run_task(&mut self, task: VirtIORngAsyncTask) {
        /*
         * QueueNotify 之前 guest 会写 avail ring/descriptor。Acquire fence
         * 与设备侧的发布顺序配对，确保 worker 看到的是已经完成初始化的队列数据。
         */
        std::sync::atomic::fence(Ordering::Acquire);

        match task {
            VirtIORngAsyncTask::Fill(request) => {
                /* 只写 descriptor 标记为 DEVICE_WRITE 的区间，绝不改 guest 只读内存。 */
                for buffer in &request.buffers {
                    let data =
                        unsafe { slice::from_raw_parts_mut(buffer.addr as *mut u8, buffer.len) };
                    rand::rng().fill_bytes(data);
                }

                /*
                 * 三段顺序不可交换：
                 *   1. 上面的 fill_bytes 已写好 guest RAM；
                 *   2. complete() 用 Release 发布 used index；
                 *   3. ISR 再用 Release 置位，guest 读中断状态时使用 Acquire。
                 * 这样 guest 看到 VRING 中断时，数据与完成表项都已经可见。
                 */
                request.completion.complete(request.used_len);
                request.isr.fetch_or(1, Ordering::Release);
            }
            VirtIORngAsyncTask::DrainBarrier(ack) => {
                /*
                 * worker 串行执行 mpsc 中的任务，因此执行到 barrier 时，此前
                 * 所有 Fill 必然已经结束，可以安全拆除队列。
                 */
                let _ = ack.send(());
            }
        }
    }

    #[cfg(test)]
    fn process_one(&mut self) -> bool {
        match self.receiver.try_recv() {
            Ok(task) => {
                self.run_task(task);
                true
            }
            Err(mpsc::error::TryRecvError::Empty | mpsc::error::TryRecvError::Disconnected) => {
                false
            }
        }
    }
}

pub(crate) struct VirtIORngDevice {
    status: u8,
    isr: Arc<AtomicU8>,
    host_feature: VirtIOFeatureSet,
    guest_feature: VirtIOFeatureSet,
    generation: u32,
    ram_base_raw: usize,
    sender: mpsc::Sender<VirtIORngAsyncTask>,
    queue: VirtQueue,
}

impl VirtIORngDevice {
    fn new(ram_base_raw: *mut u8, sender: mpsc::Sender<VirtIORngAsyncTask>) -> Self {
        info!("build virtio rng device.");

        Self {
            status: 0,
            isr: Arc::new(AtomicU8::new(0)),
            host_feature: virtio_reserved_feature::VERSION_1,
            guest_feature: 0,
            generation: 0,
            ram_base_raw: ram_base_raw as usize,
            sender,
            queue: VirtQueue::new(ram_base_raw, 0), // Configured by the driver.
        }
    }
}

impl VirtIODeviceTrait for VirtIORngDevice {
    fn get_device_id(&self) -> u16 {
        VIRTIO_DEVICE_ID_RNG
    }

    fn status(&mut self) -> &mut u8 {
        &mut self.status
    }

    fn get_generation(&self) -> u32 {
        self.generation
    }

    fn reset(&mut self) {
        info!("reset virtio rng device.");

        /*
         * 复位不能只清字段：已经排队的 worker 仍持有 guest 地址，如果马上
         * reset queue，旧任务可能继续写已经失效或重建中的 RAM。这里发送同步
         * barrier，并阻塞等待它执行完，确保所有旧请求先于复位完成。
         */
        let (drain_tx, drain_rx) = std::sync::mpsc::sync_channel(0);
        if self
            .sender
            .blocking_send(VirtIORngAsyncTask::DrainBarrier(drain_tx))
            .is_ok()
        {
            let _ = drain_rx.recv();
        }

        self.status = 0;
        self.guest_feature = 0;
        self.queue.reset();
        self.isr.store(0, Ordering::Release);
    }

    fn isr(&self) -> &AtomicU8 {
        &self.isr
    }

    fn irq_level(&mut self) -> bool {
        self.isr.load(Ordering::Acquire) != 0 && self.queue.interrupts_enabled()
    }

    fn get_host_feature(&self) -> VirtIOFeatureSet {
        self.host_feature
    }

    fn set_feature(&mut self, feature: VirtIOFeatureSet) {
        info!("set virtio rng feature.");
        /*
         * VERSION_1 是设备强制的现代 VirtIO 特性；guest 也不能请求宿主未
         * 声明支持的位。协商失败时清除 FEATURES_OK，让驱动按规范感知失败。
         */
        if feature & virtio_reserved_feature::VERSION_1 == 0
            || self.host_feature & feature != feature
        {
            self.status &= !VirtIODeviceStatus::FEATURES_OK.bits();
        } else {
            self.guest_feature = feature;
        }
    }

    fn set_queue_num(&mut self, num: u32) {
        self.queue.set_queue_num(num);
    }

    fn queue_select(&self, _idx: u32) {
        // VirtIO RNG has exactly one queue.
    }

    fn set_desc(&mut self, addr: u64) {
        self.queue.set_desc(addr);
    }

    fn set_avail(&mut self, addr: u64) {
        self.queue.set_avail(addr);
    }

    fn set_used(&mut self, addr: u64) {
        self.queue.set_used(addr);
    }

    fn manage_one_request(&mut self) -> bool {
        /*
         * 先预留队列容量再摘取请求，避免“已经从 avail ring 消费，却因为
         * worker 队列已满而无法提交”。try_reserve 失败时返回 false，
         * permit 生命周期结束时未使用容量会自动归还。
         */
        let Ok(permit) = self.sender.try_reserve() else {
            return false;
        };

        let mut buffers = Vec::new();
        let mut used_len = 0u32;
        let mut length_overflow = false;
        let ram_base_raw = self.ram_base_raw;
        /*
         * take_one_request 会沿 descriptor 的 next 链遍历，并为每个 descriptor
         * 调用回调。只有 VIRTQ_DESC_F_WRITE 表示设备可以写；读请求在这里被拒绝。
         */
        let Some(completion) = self.queue.take_one_request(|desc: &VirtQueueDesc, _idx| {
            if !desc.is_device_writable() {
                error!("virtio-rng request contains a read-only descriptor");
                return;
            }

            let Some(new_len) = used_len.checked_add(desc.len) else {
                length_overflow = true;
                return;
            };
            used_len = new_len;
            /* descriptor 中保存 guest 物理地址，这里换算成宿主可直接写的指针。 */
            buffers.push(RngRamBuffer {
                addr: desc.get_request_package::<u8>(ram_base_raw) as usize,
                len: desc.len as usize,
            });
        }) else {
            return false;
        };

        if length_overflow {
            error!("virtio-rng request length exceeds the used-ring limit");
            buffers.clear();
            used_len = 0;
        }

        permit.send(VirtIORngAsyncTask::Fill(VirtIORngRequest {
            buffers,
            used_len,
            completion,
            isr: self.isr.clone(),
        }));
        true
    }

    fn notify(&mut self, _idx: u32) {
        /*
         * QueueNotify 表示 avail ring 中出现新 head。循环处理直到队列暂时为空
         * 或 worker 队列已满，把“通知一次”扩展成“排空当前可提交请求”。
         */
        while self.manage_one_request() {}
    }

    fn queue_ready(&self) -> bool {
        self.queue.ready()
    }

    fn get_num_of_queue(&self) -> u32 {
        1
    }

    fn read_config(&mut self, _offset: u64, _len: u32) -> u64 {
        0
    }

    fn write_config(&mut self, _offset: u64, _len: u32, _data: u64) {}
}

pub struct VirtIORngDeviceBuilder {
    device: VirtIORngDevice,
    receiver: mpsc::Receiver<VirtIORngAsyncTask>,
}

impl VirtIORngDeviceBuilder {
    pub fn new(ram_base_raw: *mut u8) -> Self {
        /*
         * 有界 channel 同时限制异步任务数量；容量取 virtqueue 最大尺寸，
         * 保证正常情况下 driver 通知的请求不会因为内部队列容量不足而丢失。
         */
        let (sender, receiver) = mpsc::channel(VIRTIO_RNG_TASK_CAPACITY);
        Self {
            device: VirtIORngDevice::new(ram_base_raw, sender),
            receiver,
        }
    }

    pub fn get_and_spawner_task(self, task_spawner: &mut TaskSpawner) -> VirtIORngDevice {
        let Self { device, receiver } = self;
        /* 设备对象归板级 MMIO 使用，worker 归 TaskSpawner 管理，两者通过 channel 通信。 */
        task_spawner.register(VirtIORngAsyncWorker::new(receiver));
        device
    }

    #[cfg(test)]
    fn get_with_worker(self) -> (VirtIORngDevice, VirtIORngAsyncWorker) {
        let Self { device, receiver } = self;
        (device, VirtIORngAsyncWorker::new(receiver))
    }
}

#[cfg(test)]
mod tests {
    use std::slice;

    use super::*;
    use crate::{
        device::virtio::virtio_queue::{
            VirtQueueAvail, VirtQueueAvailFlag, VirtQueueDescFlag, VirtQueueUsed, VirtQueueUsedFlag,
        },
        ram::Ram,
        ram_config,
    };

    const QUEUE_NUM: usize = 8;
    const DESC_BASE: u64 = 0x8000_2000;
    const AVAIL_BASE: u64 = 0x8000_3000;
    const USED_BASE: u64 = 0x8000_4000;
    const BUFFER0_BASE: u64 = 0x8000_5000;
    const BUFFER1_BASE: u64 = 0x8000_5100;

    fn configured_device() -> (Ram, VirtIORngDevice, VirtIORngAsyncWorker) {
        let mut ram = Ram::new();
        let ram_base = &mut ram[0] as *mut u8;
        let (mut device, worker) = VirtIORngDeviceBuilder::new(ram_base).get_with_worker();
        device.set_queue_num(QUEUE_NUM as u32);
        device.set_desc(DESC_BASE);
        device.set_avail(AVAIL_BASE);
        device.set_used(USED_BASE);

        {
            let avail = unsafe {
                (&mut ram[(AVAIL_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                    as *mut VirtQueueAvail)
                    .as_mut()
                    .unwrap()
            };
            avail.init(VirtQueueAvailFlag::Default);
        }
        {
            let used = unsafe {
                (&mut ram[(USED_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                    as *mut VirtQueueUsed)
                    .as_mut()
                    .unwrap()
            };
            used.init(VirtQueueUsedFlag::Default);
        }

        (ram, device, worker)
    }

    fn guest_slice(ram: &Ram, address: u64, len: usize) -> &[u8] {
        let offset = (address - ram_config::BASE_ADDR) as usize;
        let base = &ram[offset] as *const u8;
        unsafe { slice::from_raw_parts(base, len) }
    }

    #[test]
    fn device_exposes_virtio_rng_identity_and_version() {
        let mut ram = Ram::new();
        let device = VirtIORngDeviceBuilder::new(&mut ram[0] as *mut u8)
            .get_with_worker()
            .0;

        assert_eq!(device.get_device_id(), 4);
        assert_eq!(
            device.get_host_feature(),
            virtio_reserved_feature::VERSION_1
        );
        assert_eq!(device.get_num_of_queue(), 1);
    }

    #[test]
    fn worker_fills_every_writable_descriptor_and_publishes_interrupt() {
        let (mut ram, mut device, mut worker) = configured_device();
        let avail = unsafe {
            &mut *(&mut ram[(AVAIL_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                as *mut VirtQueueAvail)
        };
        let avail_ring =
            VirtQueueAvail::mut_ring(avail as *mut VirtQueueAvail as u64, QUEUE_NUM as u32);
        let descriptors = unsafe {
            slice::from_raw_parts_mut(
                &mut ram[(DESC_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                    as *mut VirtQueueDesc,
                QUEUE_NUM,
            )
        };

        descriptors[0].init(
            BUFFER0_BASE,
            256,
            VirtQueueDescFlag::VIRTQ_DESC_F_WRITE | VirtQueueDescFlag::VIRTQ_DESC_F_NEXT,
            1,
        );
        descriptors[1].init(BUFFER1_BASE, 256, VirtQueueDescFlag::VIRTQ_DESC_F_WRITE, 0);
        avail_ring[0] = 0;
        avail.idx_atomic_add(1);

        assert!(device.manage_one_request());
        assert!(worker.process_one());

        let buffer0 = guest_slice(&ram, BUFFER0_BASE, 256);
        let buffer1 = guest_slice(&ram, BUFFER1_BASE, 256);
        assert!(buffer0.iter().chain(buffer1.iter()).any(|byte| *byte != 0));
        assert_eq!(device.isr().load(Ordering::Acquire), 1);
        assert!(device.irq_level());
        assert_eq!(device.queue.get_used_ring().get_index(), 1);
        let used = device.queue.get_used_ring().ring(QUEUE_NUM as u32)[0];
        assert_eq!(used.get_id(), 0);
        assert_eq!(used.get_len(), 512);
    }

    #[test]
    fn read_only_descriptor_is_not_written() {
        let (mut ram, mut device, mut worker) = configured_device();
        let avail = unsafe {
            &mut *(&mut ram[(AVAIL_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                as *mut VirtQueueAvail)
        };
        let avail_ring =
            VirtQueueAvail::mut_ring(avail as *mut VirtQueueAvail as u64, QUEUE_NUM as u32);
        let descriptors = unsafe {
            slice::from_raw_parts_mut(
                &mut ram[(DESC_BASE - ram_config::BASE_ADDR) as usize] as *mut u8
                    as *mut VirtQueueDesc,
                QUEUE_NUM,
            )
        };

        descriptors[0].init(BUFFER0_BASE, 64, VirtQueueDescFlag::empty(), 0);
        avail_ring[0] = 0;
        avail.idx_atomic_add(1);

        assert!(device.manage_one_request());
        assert!(worker.process_one());
        assert!(
            guest_slice(&ram, BUFFER0_BASE, 64)
                .iter()
                .all(|byte| *byte == 0)
        );
        assert_eq!(device.queue.get_used_ring().get_index(), 1);
        assert_eq!(
            device.queue.get_used_ring().ring(QUEUE_NUM as u32)[0].get_len(),
            0
        );
    }
}
