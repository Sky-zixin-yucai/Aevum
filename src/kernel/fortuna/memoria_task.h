#ifndef FORTUNA_MEMORIA_TASK_H
#define FORTUNA_MEMORIA_TASK_H

/*
 * 行为核挂载点。memoria 是内核的一部分，和几何、调度一样编进 fortuna；
 * 这里只负责按 10 Hz 喂它内核真值、取回驱动向量，不替它决定行为。
 */
void memoria_task_start(void);

#endif
