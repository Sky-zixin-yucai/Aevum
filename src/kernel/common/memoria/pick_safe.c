#include "pick_safe.h"

#include "project_math.h"

/* 一米内算近；再远就是"看得见但不碍事"。 */
#define SKILL_FAR ((mem_fx)65536)
/*
 * 三段扫描的初值必须是"无穷远"，不能借用 SKILL_FAR：那个只有 1.0 m，
 * 比避障警戒线还小，会把"没有障碍"读成"1 m 处有障碍"，车会一路躲空气。
 */
#define SKILL_NONE ((mem_fx)6553600) /* 100 m */
/* 最近表面 <0.30 就算被挡：这个距离再往前一步就要蹭上了。 */
#define SKILL_BLOCK ((mem_fx)19661)
/* cos 25°，正前扇区的一半宽。 */
#define SKILL_CONE_N ((mem_fx)63305)
/* cos 75°，避障扇区的边界：再侧就不挡这一步。 */
#define SKILL_CONE_S ((mem_fx)16962)
/*
 * 到点判定。原来是 0.35，只比车心大一点：车身 0.42 的半径压到圈线时，
 * 车心还在 0.7 外，看着碰到了却不算；斜着掠过圈边的轨迹步长 0.12，
 * 更可能整段都落在 0.35 外面，一整个圈白跑。放到 0.65，和车壳对齐。
 */
#define SKILL_ARRIVE ((mem_fx)42598)
/* 转向增益 0.9：再高就在目标附近过冲成锯齿。 */
#define SKILL_TURN_GAIN ((mem_fx)58982)
/* 偏得超过约 60°，先把车头转过来再给油。 */
#define SKILL_ALIGN ((mem_fx)32768)

/*
 * 避障阈值。1.20 开始收油，0.35 后退；这两个数是车长、轴距与最高速
 * 一起定的：全速 1.6 m/s 时一拍走 16 cm，1.20 到 0.35 之间还有五拍刹车。
 */
#define AVOID_WARN ((mem_fx)196608)
#define AVOID_STOP ((mem_fx)36045)
/* 两侧表面距离差 0.15 以内算等距，不强行侧移，否则正对障碍会抽。 */
#define AVOID_SIDE ((mem_fx)9830)
#define AVOID_GAIN ((mem_fx)45875)     /* 0.70：再高转弯半径太小，会绕着石头打转 */
#define AVOID_GAIN_MIN ((mem_fx)22938) /* 0.35，习惯化的底 */
#define AVOID_GAIN_UP ((mem_fx)6554)   /* 安全时每拍恢复 0.10 */
#define AVOID_GAIN_DOWN ((mem_fx)3277) /* 危情时每拍衰减 0.05 */
#define AVOID_HOLD 3u                  /* 一次侧别决定至少保持 3 拍 */
#define AVOID_STUCK 5u                 /* 5 拍没变好就换侧 */
#define AVOID_GIVEUP 30u               /* 30 拍仍危情：满舵后退 */
#define AVOID_CALM 10u                 /* 安全 10 拍才开始恢复 */
#define AVOID_BACK ((mem_fx)-32768)    /* -0.50 */
#define AVOID_BACK_THR ((mem_fx)-22938) /* -0.35：贴住后脱开的退车油门 */
#define AVOID_BACK_HALF ((mem_fx)-16384) /* -0.25：死局脱身的退车油门 */
/*
 * 退够远才停。原来 5 拍、-0.15：稳态速度只有 0.34 m/s，半秒位移不到
 * 0.05 m，退完还在原地，一给油又顶上去，贴住就变成磨。后来改成 12 拍，
 * 退半米——可"只能退半米"本身就是错的：倒车不是退一步，退一米、退三米
 * 都是正常操作，只要前面确实堵着。这个数现在只是兜底上限，真正的终止
 * 条件是"退开了"（nf 回到 AVOID_WARN 以上），退得开就继续退，退到 40 拍
 * 还没脱离才算卡死。
 */
#define AVOID_BACK_TICKS 40u
#define AVOID_NEAR_OK ((mem_fx)1311)   /* 0.02 m，判"有没有变好" */
/* 弧的横向幅度：转弯半径 1.34 m，走 90 度弧车心横移 1.34 m，留点余量。 */
#define SKILL_ARC ((mem_fx)98304)
#define SKILL_TURN_HOLD 2u
#define SKILL_TURN_RUN 30u
#define SKILL_TURN_COOL 6u
#define SKILL_TURN_THR ((mem_fx)19661) /* 0.30 */

static mem_fx clamp1(mem_fx v)
{
    return mem_clamp(v, -MEM_FX_ONE, MEM_FX_ONE);
}

/* 表面距离越近，危险度越高；WARN 外为 0，STOP 内为 1。 */
static mem_fx danger_of(mem_fx surf)
{
    if (surf >= AVOID_WARN)
        return 0;
    if (surf <= AVOID_STOP)
        return MEM_FX_ONE;
    return mem_div(mem_sub(AVOID_WARN, surf), mem_sub(AVOID_WARN, AVOID_STOP));
}

void skill_avoid_init(struct skill_avoid *a)
{
    if (a == 0)
        return;
    a->hold = 0;
    a->stuck = 0;
    a->hard = 0;
    a->calm = 0;
    a->back = 0;
    a->spin = 0;
    a->side = 0;
    a->gain = MEM_FX_ONE;
    a->last = SKILL_NONE;
    a->turn = 0;
    a->turn_hold = 0;
    a->turn_cnt = 0;
    a->turn_cool = 0;
    a->turn_dir = 1;
    a->turn_steer = 0;
}

void skill_drive(const struct skill_pose *pose, mem_u32 posed,
                 const struct skill_obs *obs, mem_u32 nobs,
                 mem_fx tx, mem_fx tz, mem_u32 mood,
                 struct skill_avoid *av, struct skill_out *out)
{
    struct skill_avoid local;
    mem_fx dx;
    mem_fx dz;
    mem_fx dist;
    mem_fx dd;
    mem_fx dot;
    mem_fx cross;
    mem_fx coserr;
    mem_fx thr;
    mem_fx nl;
    mem_fx nf;
    mem_fx nr;
    mem_fx nearest;
    mem_fx ncos;
    mem_fx nfc;
    mem_fx nlc;
    mem_fx nrc;
    mem_fx danger;
    mem_u32 i;

    if (av == 0) {
        skill_avoid_init(&local);
        av = &local;
    }

    out->throttle = 0;
    out->steer = 0;
    out->front = MEM_FX_ONE;
    out->gain = av->gain;
    out->blocked = 0;
    out->arrived = 0;

    if (!posed || pose == 0)
        return;
    if (pose->fx == 0 && pose->fz == 0)
        return;

    /*
     * 三段扇区：正前 ±25°，两侧 25°..75°。侧面与背后的障碍不参与这一拍，
     * 但它们仍然属于世界，由调用方在下一拍把新位姿交进来。
     */
    nl = SKILL_NONE;
    nf = SKILL_NONE;
    nr = SKILL_NONE;
    nfc = 0;
    nlc = 0;
    nrc = 0;
    for (i = 0; i < nobs && i < (mem_u32)SKILL_OBS; i++) {
        mem_fx ox = mem_sub(obs[i].x, pose->x);
        mem_fx oz = mem_sub(obs[i].z, pose->z);
        mem_fx od = mem_sqrt(mem_add(mem_mul(ox, ox), mem_mul(oz, oz)));
        mem_fx surf;
        mem_fx cos_a;

        if (od <= 0) {
            nf = 0;
            continue;
        }
        surf = mem_sub(od, obs[i].r);
        if (surf < 0)
            surf = 0;
        cos_a = mem_div(mem_add(mem_mul(pose->fx, ox), mem_mul(pose->fz, oz)), od);
        if (cos_a < SKILL_CONE_S)
            continue;
        if (cos_a >= SKILL_CONE_N) {
            if (surf < nf) {
                nf = surf;
                nfc = cos_a;
            }
        } else if (mem_sub(mem_mul(pose->fx, oz), mem_mul(pose->fz, ox)) > 0) {
            if (surf < nl) {
                nl = surf; /* 障碍在左 */
                nlc = cos_a;
            }
        } else {
            if (surf < nr) {
                nr = surf; /* 障碍在右 */
                nrc = cos_a;
            }
        }
    }

    nearest = nl;
    ncos = nlc;
    if (nf < nearest) {
        nearest = nf;
        ncos = nfc;
    }
    if (nr < nearest) {
        nearest = nr;
        ncos = nrc;
    }

    if (nf >= SKILL_FAR) {
        out->front = MEM_FX_ONE;
    } else {
        out->front = mem_div(nf, SKILL_FAR);
        if (out->front > MEM_FX_ONE)
            out->front = MEM_FX_ONE;
    }
    out->blocked = nearest < SKILL_BLOCK ? 1u : 0u;

    dx = mem_sub(tx, pose->x);
    dz = mem_sub(tz, pose->z);
    dist = mem_sqrt(mem_add(mem_mul(dx, dx), mem_mul(dz, dz)));

    /*
     * 到点只是事实，不是停车的命令。原来这里直接 return，等于替智能决定
     * "到了就停"；停不停该由 mood 与动作头说。动作照常算，只把归一化
     * 分母钉在下限上——目标在脚下时方向几乎无定义，不钉会满舵抖。
     */
    if (dist < SKILL_ARRIVE)
        out->arrived = 1;

    if (dist <= 0) {
        /* 目标就在脚下但没判到点：给一点转向，不给油。 */
        return;
    }

    dd = dist < (mem_fx)19661 ? (mem_fx)19661 : dist; /* 分母下限 0.30 m */

    /*
     * 坐标约定是 x 前、z 右：fx=cos h、fz=sin h，dh>0 就是车头往 +z 转，
     * 舵为正也是往 +z 转。cross = fx*dz - fz*dx 在车头朝 +x、目标在 +z 时
     * 是 +1，即 cross>0 表示目标偏在 +z 一侧（车的右边）。所以打方向与
     * cross 同号，不再取负——原来那个负号是从"x 右 z 前"的另一套约定抄来的，
     * 结果是目标在右边却往左打，车绕着圈走、一直不到点。
     */
    dot = mem_add(mem_mul(pose->fx, dx), mem_mul(pose->fz, dz));
    cross = mem_sub(mem_mul(pose->fx, dz), mem_mul(pose->fz, dx));
    /*
     * 目标偏到侧后方时，cross 在 180° 附近每拍都可能换号，直接按它打舵
     * 会让车头在 ±满舵之间来回抖，走成一条直线、最后冲出场地。所以偏角
     * 大到一定程度就把方向锁住，等它回到前方 60° 以内再放开，中间这段
     * 沿用上一拍的锁定值，不留抖的缝。
     */
    {
        mem_fx coserr_lock = mem_div(dot, dd);
        mem_fx steer_aim = clamp1(mem_mul(mem_div(cross, dd), SKILL_TURN_GAIN));

        if (coserr_lock < (mem_fx)9830) { /* 偏角大于约 81° */
            if (av->spin == 0)
                av->spin = cross > 0 ? MEM_FX_ONE : -MEM_FX_ONE;
            out->steer = av->spin;
        } else if (coserr_lock > (mem_fx)32768) { /* 回到前方 60° 以内 */
            av->spin = 0;
            out->steer = steer_aim;
        } else {
            out->steer = av->spin != 0 ? av->spin : steer_aim;
        }
    }

    coserr = mem_div(dot, dd);

    switch (mood) {
    case SKILL_WORK:
        thr = MEM_FX_ONE;
        break;
    case SKILL_SEEK:
        thr = (mem_fx)45875; /* 0.70 */
        break;
    case SKILL_AVOID:
        /*
         * 夹子：退避不许倒。要绕就往前带一点，同时打舵拐过去。
         * 原来这里给负油门，一进退避就一路倒，成了"习惯性后退"。
         * 加速时有阻力兜着，0.28 大约稳在 0.8 m/s：慢慢蹭，不会堆到满速。
         */
        thr = (mem_fx)18350; /* 0.28 */
        break;
    case SKILL_SCAN:
        thr = 0; /* 原地看，不动 */
        break;
    case SKILL_REST:
    case SKILL_IDLE:
    default:
        thr = 0;
        break;
    }

    if (thr > 0 && coserr < SKILL_ALIGN)
        thr = mem_mul(thr, (mem_fx)36045); /* 0.55：先转过来再给油 */

    /*
     * 本能：避障压过目标。方向由障碍给，油门取两者较小的那个。
     * 这一段不读核、不读 mood、不看权重——权重清零也照样这么走。
     */
    if (nearest < AVOID_WARN) {
        mem_fx steer;
        mem_fx keep;

        if (av->hold > 0)
            av->hold--;
        /*
         * 正在穿缝：只要还没退回警戒线以外就一直穿。一侧石头先转出扇区
         * 会让人误判成"另一边更空、该侧移"，穿到一半去打方向就是抖动。
         */
        if (av->side == 0 && av->hold > 0)
            av->hold = AVOID_CALM;

        /*
         * 转向要提前：0.70 舵对应转弯半径约 1.9 m，想横向错开一米得先
         * 前进两米。等到 0.55 m 才给满舵，几何上已经转不过来了。
         * 所以三米外就开始打方向，一米内给满。
         */
        danger = mem_div(mem_sub(AVOID_WARN, nearest),
                         mem_sub(AVOID_WARN, SKILL_FAR));
        danger = clamp1(danger);

        /* 同一侧反复危情，增益往下走；安全了再慢慢回来。 */
        av->calm = 0;
        if (av->gain > AVOID_GAIN_MIN) {
            if (av->gain < AVOID_GAIN_MIN + AVOID_GAIN_DOWN)
                av->gain = AVOID_GAIN_MIN;
            else
                av->gain = mem_sub(av->gain, AVOID_GAIN_DOWN);
        }

        if (av->hold == 0 && av->side == 0) {
            if (nf >= nl && nf >= nr) {
                av->side = 0; /* 缝隙在正前：直着穿，不侧移 */
                av->hold = AVOID_CALM; /* 穿缝期间别每三拍重判一次 */
            } else if (mem_add(nl, AVOID_SIDE) < nr) {
                av->side = 1; /* 左边更近，往右躲 */
            } else if (mem_add(nr, AVOID_SIDE) < nl) {
                av->side = -1; /* 右边更近，往左躲 */
            } else if (av->side == 0) {
                av->side = 1; /* 正对障碍：先选一侧，别停在墙前 */
            }
            av->hold = AVOID_HOLD;
        }

        /*
         * 侧别一旦选定就不再改，只有连续 20 拍出不来才满舵后退。
         * 曾经试过"5 拍没变好就换一侧"，在窄口里两侧交替更近，那条规则
         * 每 5 拍翻一次，车在口上左右抽，越抽越进不去。
         */
        av->last = nearest;
        /* 只有正前方贴住才算卡住：侧面有树时该继续往前绕，不该钉在原地倒。 */
        if (nf <= AVOID_STOP)
            av->hard++; /* 真贴到刹车线以内才算卡住 */
        else
            av->hard = 0;

        /*
         * 再乘一个方位权重：障碍正对时 cos 接近 1，满舵；偏到侧前方只剩
         * 零点几，转向就该收。少了这一项，障碍已经甩到侧面还在满舵拐，
         * 车会绕着它画圈，越拐越背对目标。
         */
        if (av->side == 0) {
            /* 穿缝：往两侧较空的一边微调，别撒手直冲。 */
            steer = 0;
            if (nl < SKILL_NONE && nr < SKILL_NONE) {
                steer = mem_div(mem_sub(nr, nl), mem_add(nl, nr));
                steer = mem_mul(mem_mul(steer, (mem_fx)19661), av->gain);
            }
        } else {
            steer = mem_mul((mem_fx)av->side * AVOID_GAIN, danger);
            steer = mem_mul(steer, av->gain);
            if (ncos > 0)
                steer = mem_mul(steer, ncos);
            else
                steer = 0;
        }

        /*
         * 贴到刹车线以内可以退。退是技能，退不退由动作头定；这里只给半档，
         * 够脱开，又不至于一路倒。act 接管时这段只在摆正状态下才生效。
         */
        if (nf <= AVOID_STOP) {
            keep = AVOID_BACK_HALF;
        } else {
            keep = (mem_fx)36045 +
                   mem_mul((mem_fx)29491, mem_sub(MEM_FX_ONE, danger_of(nf)));
        }

        /* 一直出不来：满舵后退，先脱离再谈目标。退半档，满档会把车甩太远。 */
        if (av->hard >= AVOID_GIVEUP) {
            steer = (mem_fx)(av->side >= 0 ? 1 : -1) * (mem_fx)45875;
            keep = AVOID_BACK_HALF;
        }

        out->steer = clamp1(steer);
        out->throttle = thr < keep ? thr : keep;
        out->gain = av->gain;
    } else {
        av->hard = 0;
        av->stuck = 0;
        if (av->hold > 0)
            av->hold--;
        if (av->calm < AVOID_CALM)
            av->calm++;
        if (av->calm >= AVOID_CALM && av->gain < MEM_FX_ONE) {
            if (av->gain > MEM_FX_ONE - AVOID_GAIN_UP)
                av->gain = MEM_FX_ONE;
            else
                av->gain = mem_add(av->gain, AVOID_GAIN_UP);
        }
        out->throttle = thr;
        out->gain = av->gain;
    }

    /*
     * 倒退锁。贴到刹车线以内就退，而且要连着退几拍：单拍一退一进会在树前
     * 变成原地磨——油门一给又顶上，撞一下速度掉到零，掉到零就转不了弯，
     * 下一拍再顶上，车就一直贴在那里。退出接触范围再重新看这一步。
     */
    /*
     * 贴住锁（夹子）。贴到刹车线以内先停住，只留满舵：不倒退，等速度归零后
     * 靠舵和前蹭脱开。以前这里连着倒退几拍，就是"习惯性后退"的直接来源。
     */
    if (nf <= AVOID_STOP && av->hard >= 6)
        av->back = 1;
    if (av->back != 0u) {
        out->steer = clamp1((mem_fx)(av->side >= 0 ? 1 : -1) * AVOID_GAIN);
        /*
         * 这里曾经给 +0.22：注释写"倒车"，油门却是正的，车贴住树只会往前顶。
         * 现在真退。0.22 的力要盖过滚阻（ROLL 0.60 / ACC 9.0 ≈ 0.067），
         * 净加速度约 -2.6 m/s²。
         *
         * 距离不设上限。12 拍是半米，40 拍是三米，都还是代码在规定"能退
         * 多远"——倒车不是退一步，前面堵着就该一直退到能走的距离。唯一
         * 的终止条件是"退开了"：前方净空回到 AVOID_WARN 以上。撞上去的
         * 那拍会重新上锁，所以它是一段一段退，不是一路倒。
         */
        out->throttle = AVOID_BACK_THR;
        out->gain = av->gain;
        if (nf > AVOID_WARN)
            av->back = 0;
    }

    /*
     * 摆正。目标偏到侧后方（偏角 60 度以外），而弧正要扫过去的那一侧又
     * 扫不开（该侧最近表面 < 1.5 m），就不沿弧蹭过去：停两拍，方向盘一次
     * 打到目标方向，再直线走或退四拍。这里不读速度——给不给油是行为，
     * 停没停稳是车的事。弧那边空着的时候它不会进来，所以稀林里看不到它，
     * 密林或贴着树时才自己切过来。
     */
    if (av->turn == 0 && av->turn_cool > 0)
        av->turn_cool--;
    if (av->turn == 0 && av->turn_cool == 0 && !out->arrived
        && coserr < (mem_fx)32768) {
        mem_fx arc_side = (cross > 0) ? nl : nr;

        if (arc_side < SKILL_ARC) {
            av->turn = 1;
            av->turn_hold = SKILL_TURN_HOLD;
            av->turn_steer = (cross > 0) ? (mem_fx)-49152 : (mem_fx)49152;
            av->turn_dir = (coserr < (mem_fx)-32768) ? -1 : 1;
        }
    }
    if (av->turn == 1) {
        out->throttle = 0;
        out->steer = av->turn_steer;
        if (av->turn_hold > 0) {
            av->turn_hold--;
        } else {
            av->turn = 2;
            av->turn_cnt = SKILL_TURN_RUN;
        }
    } else if (av->turn == 2) {
        /*
         * 退着摆正。原来是原地 0.3 油门往前开四拍——退半米、进半米，车头
         * 又转回原处，等于没倒，这就是"倒半米打方向又前进半米"的来源。
         * 摆正本来要靠退：按 |v| 的转向语义，倒车时车头照样跟着舵转，
         * 所以这里不需要再反号（反一次正好把刚转的角度转回去）。
         *
         * 退到车头朝目标（偏角 60° 以内）就结束，不设拍数上限。三十拍是
         * 三秒、退了不到两米，真要掉头常常不够；什么时候转正由角度说了算。
         */
        out->throttle = AVOID_BACK_THR;
        out->steer = av->turn_steer;
        if (coserr >= SKILL_ALIGN) {
            av->turn = 0;
            av->turn_cool = SKILL_TURN_COOL;
        }
    }
}
