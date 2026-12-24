#ifndef AEVUM_APP_PANEL_PANEL_H
#define AEVUM_APP_PANEL_PANEL_H

/*
 * 启动台页面：一块文本框，显示内核识别到的盘。
 * 只画屏，不管键盘分发（由 app/arm 的 render 任务把键转进来）。
 */

void panel_enter(void);           /* 进场时扫一次盘 */
void panel_frame(void);           /* 画一帧当前状态 */
int  panel_key(unsigned char k);  /* R 重扫；返回 1 表示这个键被页面吃掉 */

#endif
