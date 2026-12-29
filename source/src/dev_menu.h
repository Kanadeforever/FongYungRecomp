/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_DEV_MENU_H
#define FY_DEV_MENU_H

#include <stdbool.h>
#include <stdint.h>

typedef struct SDL_Window SDL_Window;

enum {
    FY_DEV_TOGGLE_ENCOUNTERS=1,
    FY_DEV_TEST_BATTLE,
    FY_DEV_FINISH_BATTLE,
    FY_DEV_SYSTEM_MENU,
    FY_DEV_MAP,
    FY_DEV_SCENE=0x10000
};

/* 普通命令使用上面的编号。场景命令减去 FY_DEV_SCENE 后，高 16 位为场景索引，低 16 位为入口号。 */
uint32_t fy_dev_menu(SDL_Window *window,const void *scene_table,unsigned scene_count,
    bool exploring,bool can_finish,bool random_encounters);

#endif
