/* SPDX-License-Identifier: GPL-3.0-only */
/* 使用主窗口所属线程的原生选择菜单。这里只读取场景目录并返回命令，游戏状态由宿主入口修改。 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "dev_menu.h"

/* 原版 SB 文件的头部和第一项目录都采用小端布局。首块的每条记录以 32 位入口编号开头。 */
static int scene_entries(FILE *file,uint16_t entries[32]) {
    unsigned char header[36];
    if (fread(header,1,sizeof(header),file)!=sizeof(header) ||
        memcmp(header,"SBBS Scene File\0\x03\x01",18) || header[20]!=1 || header[21]) return -1;
    uint16_t blocks,count;
    memcpy(&blocks,header+18,sizeof(blocks));
    uint32_t offset,size;
    memcpy(&count,header+22,sizeof(count));
    memcpy(&offset,header+24,sizeof(offset));
    memcpy(&size,header+32,sizeof(size));
    if (!blocks || count>32 || offset<20u+blocks*16u || offset>INT32_MAX || size!=count*28u ||
        fseek(file,(long)offset,SEEK_SET)) return -1;
    for (unsigned i=0;i<count;i++) {
        uint32_t record[7];
        if (fread(record,sizeof(record),1,file)!=1 || !record[0] || record[0]>UINT16_MAX) return -1;
        entries[i]=(uint16_t)record[0];
    }
    return count;
}

/* 只有原版 scenes 目录里实际存在的普通场景可以跳转。战斗场景由专用战斗入口载入。 */
static void append_scenes(HMENU menu,const unsigned char *table,unsigned count) {
    HMENU groups=CreatePopupMenu();
    if (!groups) return;
    for (unsigned start=0;start<count;start+=16) {
        unsigned end=start+16<count?start+16:count;
        HMENU group=CreatePopupMenu();
        if (!group) continue;
        for (unsigned i=start;i<end;i++) {
            const unsigned char *row=table+i*120;
            char key[13]={0},path[32];
            memcpy(key,row+12,12);
            size_t n=strspn(key,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_");
            if (!n || n!=strlen(key)) continue;
            snprintf(path,sizeof(path),"scenes/%s.SB",key);
            FILE *scene=fopen(path,"rb");
            if (!scene) continue;
            uint16_t markers[32];
            int marker_count=scene_entries(scene,markers);
            fclose(scene);
            if (marker_count<0) continue;

            wchar_t name[14]={0},wide_key[13]={0},label[64];
            int units=MultiByteToWideChar(950,0,(const char *)row,12,name,13);
            if (units<=0) name[0]=0;
            for (unsigned j=0;j<n;j++) wide_key[j]=(unsigned char)key[j];
            swprintf(label,64,L"%03u  %ls  (%ls)",i+1,name,wide_key);
            UINT_PTR base=FY_DEV_SCENE+(i<<16);
            if (marker_count<=1) {
                AppendMenuW(group,MF_STRING,base+(marker_count?markers[0]:1),label);
                continue;
            }
            HMENU entrances=CreatePopupMenu();
            if (!entrances) continue;
            for (int j=0;j<marker_count;j++) {
                wchar_t entry[20];
                swprintf(entry,20,L"入口 %u",markers[j]);
                AppendMenuW(entrances,MF_STRING,base+markers[j],entry);
            }
            if (!AppendMenuW(group,MF_POPUP,(UINT_PTR)entrances,label)) DestroyMenu(entrances);
        }
        wchar_t range[32];
        swprintf(range,32,L"场景 %03u–%03u",start+1,end);
        if (!GetMenuItemCount(group) || !AppendMenuW(groups,MF_POPUP,(UINT_PTR)group,range))
            DestroyMenu(group);
    }
    if (!GetMenuItemCount(groups) || !AppendMenuW(menu,MF_POPUP,(UINT_PTR)groups,L"场景直达"))
        DestroyMenu(groups);
}

uint32_t fy_dev_menu(SDL_Window *window,const void *scene_table,unsigned scene_count,
    bool exploring,bool can_finish,bool random_encounters) {
    HWND hwnd=SDL_GetPointerProperty(SDL_GetWindowProperties(window),SDL_PROP_WINDOW_WIN32_HWND_POINTER,NULL);
    HMENU menu=hwnd?CreatePopupMenu():NULL;
    if (!menu) return 0;
    UINT exploration=MF_STRING|(exploring?0:MF_GRAYED);
    AppendMenuW(menu,exploration,FY_DEV_SYSTEM_MENU,L"系统菜单（状态、道具、装备、存读档）");
    AppendMenuW(menu,exploration,FY_DEV_MAP,L"小地图");
    if (exploring && scene_table && scene_count) append_scenes(menu,scene_table,scene_count);
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,exploration,FY_DEV_TEST_BATTLE,L"开始测试战斗（三名敌人）");
    AppendMenuW(menu,MF_STRING|(can_finish?0:MF_GRAYED),FY_DEV_FINISH_BATTLE,L"快速结束战斗（跳过奖励）");
    AppendMenuW(menu,MF_STRING|(random_encounters?MF_CHECKED:0),FY_DEV_TOGGLE_ENCOUNTERS,L"随机遇敌");

    /* 临时释放鼠标约束，使原生菜单即使超出客户区也可点击。关闭时恢复设置。 */
    bool grabbed=SDL_GetWindowMouseGrab(window);
    if (grabbed) SDL_SetWindowMouseGrab(window,false);
    POINT anchor={12,12};
    ClientToScreen(hwnd,&anchor);
    uint32_t selected=(uint32_t)TrackPopupMenuEx(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,
        anchor.x,anchor.y,hwnd,NULL);
    DestroyMenu(menu);
    SDL_ResetKeyboard();
    if (grabbed) SDL_SetWindowMouseGrab(window,true);
    return selected;
}
