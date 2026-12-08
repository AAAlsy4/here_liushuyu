#include "io.h"
#include "power.h"
#include <stdint.h>

/*
 * ch1：在 HERE 虚拟开发板上运行的裸机终端贪吃蛇。
 *
 * 这里没有操作系统、libc 和文件系统，所有能力都来自虚拟硬件：
 *   - 0x10000000 处的 16550 UART 负责字符输入输出；
 *   - CLINT 提供的 rdtime 指令负责产生游戏节拍；
 *   - PowerOff() 通过电源管理设备结束模拟器。
 *
 * 主循环不是“按键一次就前进一步”，而是先用虚拟时间控制固定步长，
 * 再在等待下一次 tick 的间隙轮询 UART。这样游戏速度不会随宿主 CPU
 * 快慢剧烈变化，键盘输入也不会阻塞蛇的移动。
 */

#define BOARD_WIDTH 40
#define BOARD_HEIGHT 18
#define MAX_SNAKE_LENGTH (BOARD_WIDTH * BOARD_HEIGHT)

#define KEY_ESCAPE 0x1b
#define KEY_UP 'w'
#define KEY_DOWN 's'
#define KEY_LEFT 'a'
#define KEY_RIGHT 'd'

/* 8 位坐标已经足够表示 40x18 的棋盘，同时可以减小蛇身数组的占用。 */
typedef struct {
    int8_t x;
    int8_t y;
} Point;

typedef enum {
    DIRECTION_UP,
    DIRECTION_DOWN,
    DIRECTION_LEFT,
    DIRECTION_RIGHT,
} Direction;

typedef enum {
    GAME_READY,
    GAME_PLAYING,
    GAME_PAUSED,
    GAME_OVER,
} GameState;

/*
 * direction 是“本 tick 正在使用的方向”，pending_direction 是“键盘刚刚
 * 请求的方向”。把二者分开可以避免同一 tick 内连续按键造成两次转向，
 * 也使“禁止直接掉头”的判断仍以实际运动方向为基准。
 */
typedef struct {
    Point body[MAX_SNAKE_LENGTH];
    int length;
    Direction direction;
    Direction pending_direction;
    Point food;
    uint32_t score;
    uint32_t high_score;
    uint32_t random_state;
    GameState state;
} Game;

static Game game;
static uint64_t last_tick;
static int escape_state;
static int quit_requested;

static uint64_t read_time(void) {
    uint64_t value;
    /* rdtime 由模拟器的 CLINT 提供；返回值是单调递增的虚拟时间。 */
    asm volatile("rdtime %0" : "=r"(value));
    return value;
}

static int uart_can_read(void) {
    /*
     * 16550 UART 的 LSR（Line Status Register）位于基址 + 5，bit0 为 DR
     * （Data Ready）。先查询该位，才能实现不阻塞游戏循环的非阻塞输入。
     */
    return (*(volatile uint8_t*)(UART_ADDR + 5) & 1) != 0;
}

static uint8_t uart_read(void) {
    /* RBR 位于 UART 基址；读取后硬件会清除 Data Ready 状态。 */
    return *(volatile uint8_t*)UART_ADDR;
}

static void write_string(const char* text) {
    while (*text)
        uart_putc(*text++);
}

static void write_unsigned(uint32_t value) {
    char digits[10];
    int length = 0;

    do {
        digits[length++] = '0' + value % 10;
        value /= 10;
    } while (value);

    while (length)
        uart_putc(digits[--length]);
}

static uint32_t next_random(void) {
    /*
     * xorshift32：状态小、速度快，适合裸机程序。固定种子保证初始随机序列
     * 可复现，reset_game() 再混入 rdtime 的低 32 位，使每次重开有变化。
     */
    uint32_t value = game.random_state;
    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    game.random_state = value;
    return value;
}

static int points_equal(Point lhs, Point rhs) {
    return lhs.x == rhs.x && lhs.y == rhs.y;
}

static int body_contains(Point point) {
    for (int i = 0; i < game.length; ++i) {
        if (points_equal(game.body[i], point))
            return 1;
    }
    return 0;
}

static void place_food(void) {
    /*
     * 先把“空闲格”看成从 0 到 free_cells-1 的一维序列，再随机选择一个序号，
     * 最后按行优先顺序扫描到对应空闲格。这样不需要反复随机取坐标并重试，
     * 即使蛇很长也不会因为碰撞导致长时间卡住。
     */
    int free_cells = BOARD_WIDTH * BOARD_HEIGHT - game.length;
    int target = (int)(next_random() % (uint32_t)free_cells);

    for (int y = 0; y < BOARD_HEIGHT; ++y) {
        for (int x = 0; x < BOARD_WIDTH; ++x) {
            Point candidate = { (int8_t)x, (int8_t)y };
            if (body_contains(candidate))
                continue;
            if (target-- == 0) {
                game.food = candidate;
                return;
            }
        }
    }
}

static int direction_is_opposite(Direction lhs, Direction rhs) {
    /* 蛇不能直接反向进入自己的身体，因此上/下、左/右成对判断。 */
    return (lhs == DIRECTION_UP && rhs == DIRECTION_DOWN) ||
           (lhs == DIRECTION_DOWN && rhs == DIRECTION_UP) ||
           (lhs == DIRECTION_LEFT && rhs == DIRECTION_RIGHT) ||
           (lhs == DIRECTION_RIGHT && rhs == DIRECTION_LEFT);
}

static void reset_game(void) {
    /* 新游戏只重置局内状态，high_score 由调用者在重开时单独保留。 */
    game.length = 4;
    game.direction = DIRECTION_RIGHT;
    game.pending_direction = DIRECTION_RIGHT;
    game.score = 0;
    game.state = GAME_READY;
    game.random_state ^= (uint32_t)read_time();
    if (game.random_state == 0)
        game.random_state = 0x51a7e5u;

    for (int i = 0; i < game.length; ++i) {
        game.body[i].x = (int8_t)(8 - i);
        game.body[i].y = BOARD_HEIGHT / 2;
    }
    place_food();
}

static void render(void) {
    /*
     * 先在普通二维数组中拼出这一帧，再一次性输出。游戏对象和终端绘制分离，
     * step_game() 只负责状态变化，render() 只负责把状态映射为字符和颜色。
     */
    char cells[BOARD_HEIGHT][BOARD_WIDTH];

    for (int y = 0; y < BOARD_HEIGHT; ++y) {
        for (int x = 0; x < BOARD_WIDTH; ++x)
            cells[y][x] = ' ';
    }
    cells[game.food.y][game.food.x] = '*';
    for (int i = game.length - 1; i >= 0; --i) {
        cells[game.body[i].y][game.body[i].x] = i == 0 ? '@' : 'o';
    }

    /*
     * ANSI 转义序列的含义：
     *   \x1b[H 光标回左上角；\x1b[K 清到行尾；\x1b[J 清到屏幕末尾。
     * 每帧原位覆盖而不是滚动输出，所以终端画面不会不断向下增长。
     */
    write_string("\x1b[H");
    write_string("\x1b[1;36m  HERE SNAKE\x1b[0m  score ");
    write_string("\x1b[1;33m");
    write_unsigned(game.score);
    write_string("\x1b[0m  high ");
    write_string("\x1b[1;35m");
    write_unsigned(game.high_score);
    write_string("\x1b[0m      \n");

    write_string("  +");
    for (int x = 0; x < BOARD_WIDTH; ++x)
        uart_putc('-');
    write_string("+\n");

    for (int y = 0; y < BOARD_HEIGHT; ++y) {
        write_string("  |");
        for (int x = 0; x < BOARD_WIDTH; ++x) {
            char cell = cells[y][x];
            if (cell == '@')
                write_string("\x1b[1;32m@\x1b[0m");
            else if (cell == 'o')
                write_string("\x1b[32mo\x1b[0m");
            else if (cell == '*')
                write_string("\x1b[1;31m*\x1b[0m");
            else
                uart_putc(' ');
        }
        write_string("|\n");
    }

    write_string("  +");
    for (int x = 0; x < BOARD_WIDTH; ++x)
        uart_putc('-');
    write_string("+\x1b[K\n");

    switch (game.state) {
    case GAME_READY:
        write_string("  \x1b[1;33mWASD / ARROWS\x1b[0m TO START   P PAUSE   Q QUIT\x1b[K\n");
        break;
    case GAME_PLAYING:
        write_string("  \x1b[32mRUNNING\x1b[0m   WASD / ARROWS   P PAUSE   Q QUIT\x1b[K\n");
        break;
    case GAME_PAUSED:
        write_string("  \x1b[1;33mPAUSED\x1b[0m   P RESUME   R RESTART   Q QUIT\x1b[K\n");
        break;
    case GAME_OVER:
        write_string("  \x1b[1;31mGAME OVER\x1b[0m   R RESTART   Q QUIT\x1b[K\n");
        break;
    }
    write_string("\x1b[J");
}

static void finish_game(void) {
    if (game.score > game.high_score)
        game.high_score = game.score;
    game.state = GAME_OVER;
}

static void step_game(void) {
    /*
     * 只有真正进入下一 tick 时才提交 pending_direction，保证一次移动最多
     * 转向一次；反向输入会在这里被丢弃。
     */
    if (!direction_is_opposite(game.direction, game.pending_direction))
        game.direction = game.pending_direction;

    Point head = game.body[0];
    switch (game.direction) {
    case DIRECTION_UP:
        head.y--;
        break;
    case DIRECTION_DOWN:
        head.y++;
        break;
    case DIRECTION_LEFT:
        head.x--;
        break;
    case DIRECTION_RIGHT:
        head.x++;
        break;
    }

    if (head.x < 0 || head.x >= BOARD_WIDTH || head.y < 0 || head.y >= BOARD_HEIGHT) {
        finish_game();
        return;
    }

    int ate_food = points_equal(head, game.food);
    int tail_index = game.length - 1;
    for (int i = 0; i < game.length; ++i) {
        /*
         * 未吃到食物时，尾巴本 tick 会离开原格，因此新蛇头进入旧尾格是合法
         * 的；吃到食物时尾巴保留，该格也必须参与碰撞检测。
         */
        if (i != tail_index || ate_food) {
            if (points_equal(head, game.body[i])) {
                finish_game();
                return;
            }
        }
    }

    int next_length = game.length + (ate_food ? 1 : 0);
    /* 从后向前整体搬运一格，再把新头写到 body[0]，避免覆盖后续身体节点。 */
    for (int i = next_length - 1; i > 0; --i)
        game.body[i] = game.body[i - 1];
    game.body[0] = head;
    game.length = next_length;

    if (ate_food) {
        game.score += 10;
        if (game.score > game.high_score)
            game.high_score = game.score;
        if (game.length == MAX_SNAKE_LENGTH) {
            finish_game();
            return;
        }
        place_food();
    }
}

static void set_direction(Direction direction) {
    if (game.state == GAME_READY) {
        /* 第一次方向输入同时承担“开始游戏”和“对齐首次移动方向”的作用。 */
        game.direction = direction;
        game.pending_direction = direction;
        game.state = GAME_PLAYING;
        last_tick = read_time();
    } else if (game.state == GAME_PLAYING) {
        game.pending_direction = direction;
    }
}

static int handle_key(uint8_t key) {
    /*
     * 方向键在终端中不是单字节按键，而是 ESC '[' 'A/B/C/D'。escape_state
     * 实现一个极小的三状态解析器：0=普通字符，1=刚读到 ESC，2=已读到 ESC [。
     * 非方向键产生的其他 ESC 序列会被直接丢弃，不会污染游戏操作。
     */
    if (escape_state == 1) {
        if (key == '[') {
            escape_state = 2;
            return 0;
        }
        escape_state = 0;
        return 0;
    }
    if (escape_state == 2) {
        escape_state = 0;
        if (key == 'A')
            set_direction(DIRECTION_UP);
        else if (key == 'B')
            set_direction(DIRECTION_DOWN);
        else if (key == 'C')
            set_direction(DIRECTION_RIGHT);
        else if (key == 'D')
            set_direction(DIRECTION_LEFT);
        return 0;
    }

    if (key == KEY_ESCAPE) {
        escape_state = 1;
        return 0;
    }

    if (key >= 'A' && key <= 'Z')
        key = (uint8_t)(key - 'A' + 'a');

    switch (key) {
    case KEY_UP:
        set_direction(DIRECTION_UP);
        return 0;
    case KEY_DOWN:
        set_direction(DIRECTION_DOWN);
        return 0;
    case KEY_LEFT:
        set_direction(DIRECTION_LEFT);
        return 0;
    case KEY_RIGHT:
        set_direction(DIRECTION_RIGHT);
        return 0;
    case 'p':
        if (game.state == GAME_PLAYING)
            game.state = GAME_PAUSED;
        else if (game.state == GAME_PAUSED) {
            game.state = GAME_PLAYING;
            last_tick = read_time();
        }
        return 0;
    case 'r': {
        uint32_t high_score = game.high_score;
        reset_game();
        game.high_score = high_score;
        return 0;
    }
    case 'q':
        quit_requested = 1;
        return 1;
    default:
        return 0;
    }
}

static void wait_for_next_tick(uint64_t tick_interval) {
    /*
     * 忙等虚拟时间，但每次检查时间前后都轮询 UART，因此等待期间仍然可暂停、
     * 转向和退出。使用无符号减法可自然处理 mtime 回绕。
     */
    while (read_time() - last_tick < tick_interval) {
        while (uart_can_read()) {
            if (handle_key(uart_read()))
                return;
        }
    }
}

int main(void) {
    game.high_score = 0;
    game.random_state = 0x6d2b79f5u;
    reset_game();

    /*
     * 1049h 进入备用屏幕，25l 隐藏光标，2J 清屏。退出时执行相反序列，
     * 让宿主终端恢复进入游戏前的画面和光标状态。
     */
    write_string("\x1b[?1049h\x1b[?25l\x1b[2J");
    render();

    while (1) {
        if (game.state == GAME_PLAYING) {
            /* 只有游戏运行态才推进逻辑；暂停和结束态只消费输入。 */
            wait_for_next_tick(1600000);
            if (quit_requested) {
                write_string("\x1b[?25h\x1b[?1049l");
                PowerOff();
            }
            if (game.state == GAME_PLAYING) {
                step_game();
                last_tick = read_time();
            }
            render();
        } else {
            if (uart_can_read()) {
                if (handle_key(uart_read())) {
                    write_string("\x1b[?25h\x1b[?1049l");
                    PowerOff();
                }
                render();
            }
        }
    }
}
