/* ============================================================
   伽罗快跑 · C/Win32 版（纯 GDI，零第三方依赖，单文件自包含）
   竖屏三车道伪3D跑酷：太华伽罗 vs 地狱之眼宫本武藏
   ------------------------------------------------------------
   【编译】方式一（MinGW-w64 gcc）：
     gcc garo_runner.c -o garo_runner.exe -O2 -std=c99 ^
         -mwindows -lgdi32 -lmsimg32 -luser32
   【编译】方式二（本机无 gcc 时，用 pip 装的 zig 当编译器）：
     pip install ziglang
     python -m ziglang cc garo_runner.c -O2 -std=c99 ^
         -fno-lto -o garo_runner.exe -lgdi32 -lmsimg32 -luser32
   【无头自测】（不开窗口，内置 AI 跑 120 秒验证逻辑）：
     gcc garo_runner.c -o garo_test.exe -O2 -std=c99 -DTEST_MAIN
     ./garo_test.exe
   ------------------------------------------------------------
   【操作】
     ←/→ 或 A/D  换道      ↑/空格  跳（可二段跳）
     ↓/S         滑铲      J/K/F   射箭
     P/Esc       暂停      R       重开   空格 开始/继续
   【玩法】
     躲避 7 种障碍（岩石跳 / 木箱跳撞 / 水晶侧移 / 石板铲 /
     电锯 / 疾风贴地可过·跳起会撞 / 双格高墙只能换道），
     撞障碍会减速并提升身后宫本武藏的压迫值；压迫值满则被追上，
     一局结束。收集 6 种拾取：金币 / 心心（压迫值 -0.30）/
     护盾（12 秒挡一次撞击）/ 磁石（8 秒自动吸金）/
     无敌冲刺（4.5 秒速度 x1.42，撞碎障碍 +15 分）/
     双倍金币（10 秒金币 x2）。游戏速度随时间持续加快。
     最高分自动保存在同目录 garo_best.txt（首次运行生成）。
   ============================================================ */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>


/* ---------------- 基础常量 ---------------- */
#define W       540.0
#define H       960.0
#define TAU     6.28318530717958647692
#define PI2     3.14159265358979323846

#define HORIZON 310.0
#define CX      (W/2)
#define BASE_Y  (H+70)
#define FOCAL   620.0
#define PLAYER_D 170.0
#define LANE_W  206.0
#define ROAD_HALF 336.0
#define FAR_D   2800.0

#define GRAVITY 2700.0
#define JUMP_V  (-900.0)
#define JUMP_V2 (-720.0)
#define SHIELD_MAX 12.0
#define MAGNET_MAX 8.0
#define DASH_MAX   4.5
#define COIN2_MAX  10.0
#define COLLIDE_D  46.0

#define CHASE_MIN     0.06
#define CHASE_PER_HIT 0.20
#define CHASE_PER_SLOW 0.24
#define CHASE_RECOVER 0.068
#define CHASE_HEART   0.30

#define MAX_OBST 64
#define MAX_PICK 256
#define MAX_ARROW 16
#define MAX_PART 400
#define MAX_TEXT 32

/* ---------------- 工具 ---------------- */
static double frand(double a, double b){ return a + (b-a) * (rand() % 100000) / 100000.0; }
static int    frandInt(int a, int b){ return a + rand() % (b - a + 1); }
static double dclamp(double v, double a, double b){ return v < a ? a : (v > b ? b : v); }
static double dlerp(double a, double b, double t){ return a + (b-a)*t; }
static double dmax2(double a, double b){ return a > b ? a : b; }
static double dmin2(double a, double b){ return a < b ? a : b; }
static double dhash(double n){ double x = sin(n*127.1+311.7)*43758.5453; return x - floor(x); }

typedef struct { double s, y; } PR;
static PR proj(double d){ PR p; p.s = FOCAL/(d+FOCAL); p.y = HORIZON + (BASE_Y-HORIZON)*p.s; return p; }
static double laneX(double lane, double s){ return CX + (lane-1)*LANE_W*s; }

/* ---------------- 障碍种类 ---------------- */
enum { K_ROCK, K_CRATE, K_CRYSTAL, K_SLAB, K_SAW, K_GUST, K_WALL, N_KINDS };
enum { CLR_JUMP, CLR_SLIDE, CLR_DODGE, CLR_GROUND };
typedef struct {
    int clear; double h, w, lift; int span, arrowProof;
} Kind;
static const Kind KINDS[N_KINDS] = {
    /*ROCK*/    { CLR_JUMP,   82, 150,   0, 1, 0 },
    /*CRATE*/   { CLR_DODGE, 300, 140,   0, 1, 0 },
    /*CRYSTAL*/ { CLR_DODGE, 340, 128,   0, 1, 0 },
    /*SLAB*/    { CLR_SLIDE, 420, 196, 112, 1, 0 },
    /*SAW*/     { CLR_DODGE, 210, 170,   0, 1, 0 },
    /*GUST*/    { CLR_GROUND,150, 190,   0, 1, 0 },
    /*WALL*/    { CLR_DODGE, 300, 340,   0, 2, 1 },
};

typedef struct { int kind; double lane, d, seed, t; int dead; } Obst;
typedef struct { int type; double lane, d, ph; int air; } Pick;   /* type: 0币 1心 2盾 3磁 4冲 5x2 */
typedef struct { double lane, d, life, trail; } Arrow;
typedef struct { double x, y, vx, vy, life, max, r, gr; COLORREF c; } Part;
typedef struct { double x, y, life, max; wchar_t s[40]; COLORREF c; } FText;
typedef struct { double x, y, r, ph, sp; } Star;

/* ---------------- 状态 ---------------- */
enum { ST_MENU, ST_PLAYING, ST_PAUSED, ST_CAUGHT, ST_OVER };

static struct {
    int lane; double laneF, tilt;
    double jumpH, vy; int onGround, jumps;
    int sliding; double slideT;
    double runPhase, inv, shieldT, dashT;
    double shootCd, shootFlash;
} P;

static struct {
    double pressure, laneF; int side; double sideT;
    double runPhase, lunge, beatT;
} CH;

static struct {
    int state;
    double t, elapsed, speed, travel;
    double distance; int score, coins, bonus, best;
    int shake, flashR, flashG, flashB; double flash;
    double speedMul, slowT, catchT; int caught;
    double spawnTravel, nextGap; int stageIdx;
    double heartTimer, shieldTimer, magnetTimer, magnetT;
    double dashTimer, x2Timer, x2T;
    Obst  obst[MAX_OBST];   int nObst;
    Pick  pick[MAX_PICK];   int nPick;
    Arrow arr[MAX_ARROW];   int nArr;
    Part  part[MAX_PART];   int nPart;
    FText ftex[MAX_TEXT];   int nText;
    Star  star[110];
    Star  fly[16];
} G;

static int slideHeld = 0;

/* ---------------- 星空 ---------------- */
static void buildStars(void){
    int i;
    for (i = 0; i < 110; i++){
        G.star[i].x  = frand(0, W);
        G.star[i].y  = frand(0, HORIZON-20);
        G.star[i].r  = frand(0.5, 1.7);
        G.star[i].ph = frand(0, TAU);
        G.star[i].sp = frand(0.6, 2.0);
    }
    for (i = 0; i < 16; i++){
        G.fly[i].x  = frand(0, W);
        G.fly[i].y  = frand(HORIZON+60, H-120);
        G.fly[i].ph = frand(0, TAU);
        G.fly[i].sp = frand(0.5, 1.4);
        G.fly[i].r  = frand(1.1, 2.4);
    }
}

/* ---------------- 最高分存档 ---------------- */
static void loadBest(void){
    FILE *f = fopen("garo_best.txt", "r");
    G.best = 0;
    if (f){ int v = 0; if (fscanf(f, "%d", &v) == 1) G.best = v; fclose(f); }
}
static void saveBest(void){
    FILE *f = fopen("garo_best.txt", "w");
    if (f){ fprintf(f, "%d", G.best); fclose(f); }
}

/* ---------------- 粒子 ---------------- */
static void addPart(double x,double y,double vx,double vy,double life,double r,double gr,COLORREF c){
    Part *p;
    if (G.nPart >= MAX_PART) return;
    p = &G.part[G.nPart++];
    p->x=x; p->y=y; p->vx=vx; p->vy=vy;
    p->life=life; p->max=life; p->r=r; p->gr=gr; p->c=c;
}
static void puff(double x, int n){
    int i; double gy = proj(PLAYER_D).y;
    for (i = 0; i < n; i++)
        addPart(x+frand(-16,16), gy+frand(-4,4), frand(-90,90), frand(-70,-10),
                frand(0.3,0.55), frand(1.6,3.4), 240, RGB(190,160,220));
}
static void ringBurst(double x, double y, COLORREF c){
    int i;
    for (i = 0; i < 16; i++){
        double a = i/16.0*TAU, sp = frand(90,210);
        addPart(x, y, cos(a)*sp, sin(a)*sp, frand(0.3,0.5), frand(1.5,3), 0, c);
    }
}
static void burstDebris(double x, double y, COLORREF c, int n){
    int i;
    for (i = 0; i < n; i++)
        addPart(x, y, frand(-230,230), frand(-300,-40),
                frand(0.4,0.85), frand(2,4.5), 950, c);
}
static void pushText(double x, double y, double life, const wchar_t *s, COLORREF c){
    FText *t;
    if (G.nText >= MAX_TEXT) return;
    t = &G.ftex[G.nText++];
    t->x=x; t->y=y; t->life=life; t->max=life; t->c=c;
    wcsncpy(t->s, s, 39); t->s[39] = 0;
}

/* ---------------- 生成 ---------------- */
static int pickKind(void){
    double t = G.elapsed, r = frand(0,1);
    if (t < 7)  return K_ROCK;
    if (t < 15) return r < 0.62 ? K_ROCK : (r < 0.86 ? K_CRATE : K_SLAB);
    if (t < 30) return r < 0.28 ? K_ROCK : r < 0.48 ? K_CRATE : r < 0.68 ? K_SLAB
                     : r < 0.86 ? K_GUST : K_CRYSTAL;
    return r < 0.22 ? K_ROCK : r < 0.40 ? K_CRATE : r < 0.56 ? K_SLAB
         : r < 0.72 ? K_GUST : r < 0.87 ? K_SAW : K_CRYSTAL;
}
static void addObst(int kind, double lane, double d){
    Obst *o;
    if (G.nObst >= MAX_OBST) return;
    o = &G.obst[G.nObst++];
    o->kind=kind; o->lane=lane; o->d=d;
    o->seed=frand(0,100); o->t=0; o->dead=0;
}
static void addPick(int type, double lane, double d, int air){
    Pick *k;
    if (G.nPick >= MAX_PICK) return;
    k = &G.pick[G.nPick++];
    k->type=type; k->lane=lane; k->d=d; k->air=air; k->ph=frand(0,TAU);
}
static void spawnGroup(void){
    int lanes[3] = {0,1,2}, i, j, tmp, count, blocked[2], freeLane;
    for (i = 2; i > 0; i--){
        j = frandInt(0,i); tmp=lanes[i]; lanes[i]=lanes[j]; lanes[j]=tmp;
    }
    if (G.elapsed > 24 && frand(0,1) < 0.20){
        int wl = frandInt(0,1), free = wl==0 ? 2 : 0;
        addObst(K_WALL, wl, FAR_D + frand(0,120));
        if (frand(0,1) < 0.6){
            double d0 = FAR_D - frand(60,280);
            for (i = 0; i < 5; i++) addPick(0, free, d0 + i*130, 0);
        }
        return;
    }
    count = (G.elapsed > 12 && frand(0,1) < 0.45) ? 2 : 1;
    blocked[0]=lanes[0]; blocked[1]=lanes[1];
    freeLane = lanes[count];
    for (i = 0; i < count; i++)
        addObst(pickKind(), blocked[i], FAR_D + frand(0,120));
    if (frand(0,1) < 0.72){
        double d0 = FAR_D - frand(60,320);
        int n = frandInt(4,7);
        if (frand(0,1) < 0.25 && count == 1){
            int from = freeLane, to = freeLane==0 ? 2 : 0;
            for (i = 0; i < n; i++)
                addPick(0, dlerp(from,to,i/(double)(n-1)), d0+i*130, 0);
        } else {
            for (i = 0; i < n; i++)
                addPick(0, freeLane, d0+i*130, i>0 && i<n-1 && frand(0,1)<0.2);
        }
    }
}
static void spawnHeart(void){ addPick(1, frandInt(0,2), FAR_D+200, 1); }
static void spawnPower(int type){ addPick(type, frandInt(0,2), FAR_D+200, 0); }

/* ---------------- 流程 ---------------- */
static int calcScore(void){ return (int)(G.distance/10) + G.coins*10 + G.bonus; }

static void resetGame(void){
    G.elapsed=0; G.speed=640; G.distance=0; G.score=0; G.coins=0; G.bonus=0;
    G.spawnTravel=0; G.nextGap=1500; G.stageIdx=0;
    G.heartTimer=15; G.shieldTimer=20; G.magnetTimer=30; G.magnetT=0;
    G.dashTimer=14; G.x2Timer=24; G.x2T=0;
    G.nObst=0; G.nPick=0; G.nArr=0; G.nPart=0; G.nText=0;
    G.shake=0; G.flash=0;
    G.speedMul=1; G.slowT=0; G.catchT=0; G.caught=0;

    P.lane=1; P.laneF=1; P.tilt=0;
    P.jumpH=0; P.vy=0; P.onGround=1; P.jumps=0;
    P.sliding=0; P.slideT=0; P.inv=0;
    P.shieldT=0; P.dashT=0;
    P.shootCd=0; P.shootFlash=0; P.runPhase=0;
    slideHeld=0;

    CH.pressure=CHASE_MIN; CH.laneF=1; CH.side=1; CH.sideT=4;
    CH.runPhase=0; CH.lunge=0; CH.beatT=0;
}
static void startGame(void){ resetGame(); G.state = ST_PLAYING; }

static void gameOver(int byChase){
    int isRecord;
    G.state = ST_OVER;
    G.score = calcScore();
    G.shake = byChase ? 22 : 16;
    isRecord = G.score > G.best;
    if (isRecord){ G.best = G.score; saveBest(); }
    (void)byChase;
}
static void togglePause(void){
    if (G.state == ST_PLAYING) G.state = ST_PAUSED;
    else if (G.state == ST_PAUSED) G.state = ST_PLAYING;
}

/* ---------------- 动作 ---------------- */
static void moveLane(int dir){
    int t;
    if (G.state != ST_PLAYING) return;
    t = (int)dclamp(P.lane+dir, 0, 2);
    if (t == P.lane){ P.tilt = dir*0.6; return; }
    P.lane = t; P.tilt = dir*1.1;
}
static void startSlide(void){
    if (G.state != ST_PLAYING) return;
    if (!P.onGround){ P.vy += 520; return; }
    P.slideT = 0.6;
}
static void tryJump(void){
    if (G.state != ST_PLAYING) return;
    if (P.sliding){ P.slideT = 0; P.sliding = 0; }
    if (P.onGround){
        P.vy = JUMP_V; P.onGround = 0; P.jumps = 1;
        puff(laneX(P.laneF, proj(PLAYER_D).s), 8);
    } else if (P.jumps < 2){
        P.vy = JUMP_V2; P.jumps = 2;
        ringBurst(laneX(P.laneF, proj(PLAYER_D).s), proj(PLAYER_D).y-60,
                  RGB(160,120,230));
    }
}
static void shoot(void){
    Arrow *a;
    if (G.state != ST_PLAYING || P.shootCd > 0 || G.nArr >= MAX_ARROW) return;
    P.shootCd = 0.72; P.shootFlash = 0.18;
    a = &G.arr[G.nArr++];
    a->lane = (int)(P.laneF + 0.5); a->d = PLAYER_D + 30; a->life = 1.1; a->trail = 0;
    if (G.shake < 3) G.shake = 3;
}

/* ---------------- 被撞 / 被追上 ---------------- */
static void catchPlayer(void){
    if (G.state != ST_PLAYING) return;
    G.state = ST_CAUGHT; G.catchT = 0; G.slowT = 0;
    CH.pressure = 1; CH.lunge = 1;
    G.shake = 20; G.flash = 1;
    G.flashR=255; G.flashG=50; G.flashB=50;
    pushText(CX, 470, 1.15, L"被 追 上", RGB(255,90,90));
}
static void hurt(void){
    PR pr = proj(PLAYER_D);
    P.inv = 1.3;
    G.shake = 14; G.flash = 0.85;
    G.flashR=255; G.flashG=70; G.flashB=120;
    G.slowT = 0.62;
    if (G.speedMul > 0.6) G.speedMul = 0.6;
    CH.pressure = dclamp(CH.pressure + CHASE_PER_HIT, 0, 1);
    CH.lunge = 1;
    pushText(laneX(P.laneF,pr.s), pr.y-240*pr.s, 0.9, L"减速！", RGB(255,120,150));
    if (CH.pressure >= 1) catchPlayer();
}

/* ---------------- 玩家更新 ---------------- */
static void updatePlayer(double dt){
    double diff, step;
    P.laneF += dclamp(P.lane - P.laneF, -dt*6.4, dt*6.4);

    P.slideT = dmax2(0, P.slideT - dt);
    P.sliding = (slideHeld || P.slideT > 0) && P.onGround && G.state == ST_PLAYING;

    if (!P.onGround){
        P.vy += GRAVITY * dt;
        P.jumpH -= P.vy * dt;
        if (P.jumpH <= 0 && P.vy > 0){
            P.jumpH = 0; P.vy = 0; P.onGround = 1; P.jumps = 0;
            if (G.state == ST_PLAYING)
                puff(laneX(P.laneF, proj(PLAYER_D).s), 5);
        }
    }
    if (P.onGround) P.runPhase += dt * (8 + G.speed/160) * (0.55 + 0.45*G.speedMul);
    else            P.runPhase += dt * 3.4;
    P.inv = dmax2(0, P.inv - dt);

    if (P.dashT > 0 && frand(0,1) < dt*30){
        double sx = laneX(P.laneF, proj(PLAYER_D).s);
        addPart(sx+frand(-22,22), proj(PLAYER_D).y-frand(20,130),
                frand(-60,60), frand(-160,-40), frand(0.2,0.42), frand(1.6,3.6),
                -60, frand(0,1)<0.6 ? RGB(255,190,90) : RGB(255,232,170));
    }
    if (P.onGround && G.state != ST_PAUSED && frand(0,1) < dt*8){
        double sx = laneX(P.laneF, proj(PLAYER_D).s);
        addPart(sx+frand(-18,18), proj(PLAYER_D).y-frand(0,4),
                frand(-30,30), frand(-36,-6), frand(0.25,0.45), frand(0.8,1.8),
                220, RGB(190,220,240));
    }
    (void)diff; (void)step;
}

/* ---------------- 追兵更新 ---------------- */
static void updateChaser(double dt){
    int playing = G.state == ST_PLAYING;
    if (playing){
        double delta = -CHASE_RECOVER;
        if (G.speedMul < 0.97) delta += (1 - G.speedMul) * CHASE_PER_SLOW;
        CH.pressure = dclamp(CH.pressure + delta*dt, CHASE_MIN, 1.2);
    }
    CH.laneF += dclamp(P.laneF - CH.laneF, -dt*2.3, dt*2.3);
    CH.sideT -= dt;
    if (CH.sideT <= 0){ CH.sideT = frand(3.4,6.2); CH.side *= -1; }
    CH.lunge = dmax2(0, CH.lunge - dt*2.6);
    CH.runPhase += dt * (6.2 + G.speed/210) * (0.55 + 0.45*G.speedMul);
    if (playing && CH.pressure >= 1) catchPlayer();
}

/* ---------------- 障碍判定 ---------------- */
static int laneOverlap(const Obst *o){
    double span = KINDS[o->kind].span;
    double lo = o->lane - 0.56, hi = o->lane + span - 1 + 0.56;
    return P.laneF > lo && P.laneF < hi;
}
static int cleared(const Obst *o){
    const Kind *k = &KINDS[o->kind];
    if (k->clear == CLR_JUMP)   return P.jumpH > k->h + 8;
    if (k->clear == CLR_SLIDE)  return P.sliding && P.jumpH < 26;
    if (k->clear == CLR_GROUND) return P.jumpH < 70;
    return 0;
}

/* ---------------- 世界更新 ---------------- */
static void updateWorld(double dt, double dz){
    int playing = G.state == ST_PLAYING;
    int i, j;

    for (i = G.nObst-1; i >= 0; i--){
        Obst *o = &G.obst[i];
        o->d -= dz; o->t += dt;
        if (o->d < -140 || o->dead){
            G.obst[i] = G.obst[--G.nObst];
        }
    }
    for (i = G.nPick-1; i >= 0; i--){
        Pick *k = &G.pick[i];
        k->d -= dz; k->ph += dt*3.4;
        if (k->d < -140) G.pick[i] = G.pick[--G.nPick];
    }
    if (G.magnetT > 0 && playing){
        for (i = 0; i < G.nPick; i++){
            Pick *k = &G.pick[i];
            if (k->type != 0) continue;
            if (k->d > PLAYER_D+900 || k->d < PLAYER_D-40) continue;
            {
                double pull = dmin2(1, dt*5.0);
                k->lane += (P.laneF - k->lane) * pull;
                k->d    += (PLAYER_D - k->d)   * pull;
                if (frand(0,1) < 0.3){
                    PR pr = proj(k->d);
                    addPart(laneX(k->lane,pr.s), pr.y-54*pr.s,
                            frand(-26,26), frand(-26,26), 0.28, 1.8, 0,
                            RGB(160,220,255));
                }
            }
        }
    }
    /* 箭 */
    for (i = G.nArr-1; i >= 0; i--){
        Arrow *a = &G.arr[i];
        Obst *hit = NULL; double best = 1e9;
        a->d += 3400*dt; a->life -= dt; a->trail += dt;
        if (a->trail > 0.02){
            PR pr = proj(a->d);
            a->trail = 0;
            addPart(laneX(a->lane,pr.s), pr.y-74*pr.s,
                    frand(-16,16), frand(-16,16), 0.26, frand(1.4,2.8), 0,
                    RGB(140,225,244));
        }
        for (j = 0; j < G.nObst; j++){
            Obst *o = &G.obst[j];
            double dd;
            if (o->dead || KINDS[o->kind].arrowProof) continue;
            if ((int)o->lane != (int)a->lane) continue;
            dd = o->d - a->d;
            if (dd > -90 && dd < 150 && fabs(dd) < best){ best = fabs(dd); hit = o; }
        }
        if (hit){
            PR pr = proj(hit->d);
            double hx = laneX(hit->lane,pr.s);
            double hy = pr.y - (hit->kind==K_SLAB ? 250 : hit->kind==K_GUST ? 170 : 90)*pr.s;
            hit->dead = 1;
            burstDebris(hx, hy, RGB(140,225,244), 18);
            pushText(hx, hy, 0.9, L"+20", RGB(140,225,244));
            G.bonus += 20;
            if (G.shake < 6) G.shake = 6;
            G.arr[i] = G.arr[--G.nArr];
            continue;
        }
        if (a->d > FAR_D || a->life <= 0) G.arr[i] = G.arr[--G.nArr];
    }

    if (!playing) return;

    /* 碰撞：障碍 */
    if (P.inv <= 0){
        for (i = G.nObst-1; i >= 0; i--){
            Obst *o = &G.obst[i];
            PR pr; double hx;
            if (o->dead) continue;
            if (fabs(o->d - PLAYER_D) > COLLIDE_D) continue;
            if (!laneOverlap(o)) continue;
            if (P.dashT <= 0 && cleared(o)) continue;

            o->dead = 1;
            pr = proj(o->d);
            hx = laneX(o->lane, pr.s);
            burstDebris(hx, pr.y-90*pr.s, RGB(220,90,140), 16);
            if (P.dashT > 0){
                burstDebris(hx, pr.y-120*pr.s, RGB(255,200,110), 20);
                ringBurst(hx, pr.y-90*pr.s, RGB(255,214,120));
                G.bonus += 15;
                pushText(hx, pr.y-210*pr.s, 0.8, L"撞碎 +15", RGB(255,214,120));
                if (G.shake < 7) G.shake = 7;
            } else if (P.shieldT > 0){
                P.shieldT = 0; P.inv = 1.1;
                G.shake = 11; G.flash = 0.45;
                G.flashR=120; G.flashG=220; G.flashB=255;
                ringBurst(hx, pr.y-80*pr.s, RGB(150,230,255));
                burstDebris(hx, pr.y-90*pr.s, RGB(150,230,255), 14);
                pushText(hx, pr.y-210*pr.s, 1.1, L"护盾破碎", RGB(150,230,255));
            } else {
                hurt();
            }
            break;
        }
    }
    /* 碰撞：拾取 */
    for (i = G.nPick-1; i >= 0; i--){
        Pick *k = &G.pick[i];
        PR pr; double kx, ky;
        if (fabs(k->d - PLAYER_D) > 62) continue;
        if (fabs(k->lane - P.laneF) > 0.52) continue;
        if (k->air && P.jumpH < 55) continue;
        if (!k->air && k->type == 0 && P.jumpH > 210) continue;

        pr = proj(k->d);
        kx = laneX(k->lane, pr.s);
        ky = pr.y - (k->air ? 150 : 46) * pr.s;

        if (k->type == 0){
            int dbl = G.x2T > 0;
            G.coins += dbl ? 2 : 1;
            pushText(kx, ky-8, 0.7, dbl ? L"+2 ×2" : L"+1", RGB(255,214,120));
            ringBurst(kx, ky, dbl ? RGB(255,190,90) : RGB(255,214,120));
            if (dbl) ringBurst(kx, ky-22, RGB(255,230,150));
        } else if (k->type == 1){
            int wasFar = CH.pressure <= CHASE_MIN + 0.001;
            CH.pressure = dmax2(CHASE_MIN, CH.pressure - CHASE_HEART);
            if (wasFar){
                G.bonus += 30;
                pushText(kx, ky-10, 0.9, L"+30", RGB(255,110,150));
            } else {
                pushText(kx, ky-10, 1.0, L"甩开！", RGB(255,110,150));
                pushText(kx, ky-34, 0.9, L"宫本落后", RGB(255,150,170));
            }
            ringBurst(kx, ky, RGB(255,110,150));
        } else if (k->type == 2){
            P.shieldT = SHIELD_MAX;
            pushText(kx, ky-12, 1.1, L"护盾！", RGB(150,230,255));
            ringBurst(kx, ky, RGB(150,230,255));
        } else if (k->type == 3){
            G.magnetT = MAGNET_MAX;
            pushText(kx, ky-12, 1.1, L"磁石！", RGB(255,150,190));
            ringBurst(kx, ky, RGB(255,150,190));
        } else if (k->type == 4){
            P.dashT = DASH_MAX;
            if (G.shake < 6) G.shake = 6;
            G.flash = 0.35; G.flashR=255; G.flashG=200; G.flashB=110;
            pushText(kx, ky-12, 1.2, L"无敌冲刺！", RGB(255,200,110));
            ringBurst(kx, ky, RGB(255,200,110));
        } else {
            G.x2T = COIN2_MAX;
            pushText(kx, ky-12, 1.2, L"金币 ×2！", RGB(255,220,120));
            ringBurst(kx, ky, RGB(255,220,120));
        }
        G.pick[i] = G.pick[--G.nPick];
    }
}

/* ---------------- 粒子更新 ---------------- */
static void updateParticles(double dt){
    int i;
    for (i = G.nPart-1; i >= 0; i--){
        Part *p = &G.part[i];
        p->life -= dt;
        if (p->life <= 0){ G.part[i] = G.part[--G.nPart]; continue; }
        p->x += p->vx*dt; p->y += p->vy*dt;
        p->vy += p->gr*dt; p->vx *= 0.99;
    }
    for (i = G.nText-1; i >= 0; i--){
        FText *t = &G.ftex[i];
        t->life -= dt; t->y -= 48*dt;
        if (t->life <= 0) G.ftex[i] = G.ftex[--G.nText];
    }
    for (i = 0; i < 16; i++){
        Star *f = &G.fly[i];
        f->ph += dt*f->sp;
        f->x += sin(f->ph)*12*dt;
        f->y -= G.speed*dt*0.05;
        if (f->y < HORIZON+30){ f->y = frand(H-240, H-90); f->x = frand(0,W); }
    }
}

/* ---------------- 主更新 ---------------- */
static void update(double dt){
    G.t += dt;
    if (G.state == ST_PLAYING){
        double e = G.speedMul * 0; (void)e;
        G.elapsed += dt;
        G.speed = 640 + dmin2(G.elapsed*16, 1000) + dmin2(dmax2(G.elapsed-60,0)*6, 340);
        {
            int stage = (int)(G.elapsed/30);
            if (stage > G.stageIdx){
                wchar_t buf[40];
                G.stageIdx = stage;
                G.flash = 0.35; G.flashR=255; G.flashG=214; G.flashB=120;
                wsprintfW(buf, L"节奏加速 ×%d", stage+1);
                pushText(CX, 380, 1.5, buf, RGB(255,214,120));
            }
        }
    }
    if (G.state == ST_PLAYING){
        double target, rate;
        G.slowT = dmax2(0, G.slowT - dt);
        target = G.slowT > 0 ? 0.52 : 1;
        rate = target < G.speedMul ? 14 : 2.4;
        G.speedMul += (target - G.speedMul) * dmin2(1, dt*rate);
    }
    {
        double eff = G.speed
            * (G.state == ST_PLAYING ? G.speedMul : 1)
            * (G.state == ST_PLAYING && P.dashT > 0 ? 1.42 : 1);
        double dz;
        if      (G.state == ST_PLAYING) dz = eff*dt;
        else if (G.state == ST_MENU)    dz = 300*dt;
        else if (G.state == ST_CAUGHT)  dz = G.speed*0.42*(1-dclamp(G.catchT/1.2,0,1))*dt;
        else                            dz = G.speed*0.25*dt;
        G.travel += dz;
        if (G.state == ST_PLAYING || G.state == ST_CAUGHT) G.distance += dz*0.5;

        if (G.state == ST_PLAYING || G.state == ST_CAUGHT || G.state == ST_MENU)
            updatePlayer(dt);

        if (G.state == ST_PLAYING){
            G.spawnTravel += dz;
            if (G.spawnTravel >= G.nextGap){
                G.spawnTravel = 0;
                spawnGroup();
                G.nextGap = G.speed*frand(0.58,0.92) + 150;
            }
            G.heartTimer -= dt;
            if (G.heartTimer <= 0){
                G.heartTimer = frand(22,32);
                if (CH.pressure > 0.18) spawnHeart();
            }
            G.shieldTimer -= dt;
            if (G.shieldTimer <= 0){
                G.shieldTimer = frand(26,40);
                if (P.shieldT <= 0) spawnPower(2);
            }
            G.magnetTimer -= dt;
            if (G.magnetTimer <= 0){
                G.magnetTimer = frand(30,46);
                if (G.magnetT <= 0) spawnPower(3);
            }
            G.dashTimer -= dt;
            if (G.dashTimer <= 0){
                G.dashTimer = frand(24,38);
                if (P.dashT <= 0) spawnPower(4);
            }
            G.x2Timer -= dt;
            if (G.x2Timer <= 0){
                G.x2Timer = frand(26,40);
                if (G.x2T <= 0) spawnPower(5);
            }
            P.shieldT = dmax2(0, P.shieldT-dt);
            P.dashT   = dmax2(0, P.dashT-dt);
            G.magnetT = dmax2(0, G.magnetT-dt);
            G.x2T     = dmax2(0, G.x2T-dt);
        }
        updateChaser(dt);

        if (G.state == ST_CAUGHT){
            G.catchT += dt;
            if (G.catchT > 1.25){ G.caught = 1; gameOver(1); }
        }
        updateWorld(dt, dz);
    }
    updateParticles(dt);

    if (G.shake > 0) G.shake = dmax2(0, G.shake - (int)(55*dt) - 1);
    if (G.shake > 0 && 55*dt < 1 && G.shake < 1) G.shake = 0;
    G.flash = dmax2(0, G.flash - dt*2.6);
    P.shootCd = dmax2(0, P.shootCd - dt);
    P.shootFlash = dmax2(0, P.shootFlash - dt);
    P.tilt *= pow(0.0015, dt);

    if (G.state == ST_PLAYING) G.score = calcScore();
}

/* ============================================================
   GDI 绘制辅助
   ============================================================ */
static void fill_r(HDC dc,int x,int y,int w,int h,COLORREF c){
    HBRUSH b = CreateSolidBrush(c); RECT rc = {x,y,x+w,y+h};
    FillRect(dc,&rc,b); DeleteObject(b);
}
static void fill_r_a(HDC dc,int x,int y,int w,int h,COLORREF c,int alpha){
    static HDC bdc = NULL; static HBITMAP bbmp = NULL;
    HBRUSH b; RECT rc; BLENDFUNCTION bf;
    if (!bdc){
        bdc = CreateCompatibleDC(dc);
        bbmp = CreateCompatibleBitmap(dc, W, H);
        SelectObject(bdc, bbmp);
    }
    b = CreateSolidBrush(c); rc.left=0; rc.top=0; rc.right=w; rc.bottom=h;
    FillRect(bdc,&rc,b); DeleteObject(b);
    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = (BYTE)alpha; bf.AlphaFormat = 0;
    AlphaBlend(dc,x,y,w,h,bdc,0,0,w,h,bf);
}
static void ell(HDC dc,double cx,double cy,double rx,double ry,COLORREF c){
    HBRUSH b = CreateSolidBrush(c);
    SelectObject(dc, b);
    Ellipse(dc,(int)(cx-rx),(int)(cy-ry),(int)(cx+rx),(int)(cy+ry));
    DeleteObject(b);
}
static void ell_a(HDC dc,double cx,double cy,double rx,double ry,COLORREF c,int alpha){
    static HDC bdc = NULL; static HBITMAP bbmp = NULL;
    HBRUSH b; RECT rc; BLENDFUNCTION bf; int w=(int)rx, h=(int)ry;
    if (w<1||h<1) return;
    if (!bdc){
        bdc = CreateCompatibleDC(dc);
        bbmp = CreateCompatibleBitmap(dc, W, H);
        SelectObject(bdc, bbmp);
    }
    b = CreateSolidBrush(c); rc.left=0; rc.top=0; rc.right=w*2; rc.bottom=h*2;
    FillRect(bdc,&rc,b); DeleteObject(b);
    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = (BYTE)alpha; bf.AlphaFormat = 0;
    AlphaBlend(dc,(int)(cx-rx),(int)(cy-ry),w*2,h*2,bdc,0,0,w*2,h*2,bf);
}
static void poly_d(HDC dc,const double *xy,int n,COLORREF c){
    POINT pt[24]; int i;
    HBRUSH b;
    if (n > 24) n = 24;
    for (i = 0; i < n; i++){ pt[i].x = (LONG)xy[i*2]; pt[i].y = (LONG)xy[i*2+1]; }
    b = CreateSolidBrush(c);
    SelectObject(dc,b);
    Polygon(dc,pt,n);
    DeleteObject(b);
}
static void seg(HDC dc,double x1,double y1,double x2,double y2,double w,COLORREF c){
    HPEN p = CreatePen(PS_GEOMETRIC|PS_ENDCAP_ROUND,(int)w,c);
    SelectObject(dc,p);
    MoveToEx(dc,(int)x1,(int)y1,NULL); LineTo(dc,(int)x2,(int)y2);
    DeleteObject(p);
}
static void poly_l(HDC dc,const double *xy,int n,double w,COLORREF c){
    HPEN p = CreatePen(PS_GEOMETRIC|PS_ENDCAP_ROUND|PS_JOIN_ROUND,(int)w,c);
    POINT pt[24]; int i;
    if (n > 24) n = 24;
    for (i = 0; i < n; i++){ pt[i].x=(LONG)xy[i*2]; pt[i].y=(LONG)xy[i*2+1]; }
    SelectObject(dc,p);
    Polyline(dc,pt,n);
    DeleteObject(p);
}
static void qcurve(HDC dc,double x0,double y0,double cx,double cy,double x1,double y1,double w,COLORREF c){
    double xy[17*2]; int i;
    for (i = 0; i <= 16; i++){
        double t = i/16.0, mt = 1-t;
        xy[i*2]   = mt*mt*x0 + 2*mt*t*cx + t*t*x1;
        xy[i*2+1] = mt*mt*y0 + 2*mt*t*cy + t*t*y1;
    }
    poly_l(dc,xy,17,w,c);
}
static COLORREF mixc(COLORREF a, COLORREF b, double t){
    int r = (int)dlerp(GetRValue(a),GetRValue(b),t);
    int g = (int)dlerp(GetGValue(a),GetGValue(b),t);
    int bl= (int)dlerp(GetBValue(a),GetBValue(b),t);
    return RGB(r,g,bl);
}
static void vgrad(HDC dc,int x,int y,int w,int h,COLORREF c1,COLORREF c2,int bands){
    int i;
    for (i = 0; i < bands; i++){
        fill_r(dc, x, y + h*i/bands, w, h/bands+1, mixc(c1,c2,i/(double)(bands-1)));
    }
}

/* 字体 */
static HFONT f_big, f_mid, f_t20, f_t16, f_t13;
static void makeFonts(void){
    f_big  = CreateFontW(64,0,0,0,FW_BOLD,0,0,0,GB2312_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
    f_mid  = CreateFontW(34,0,0,0,FW_BOLD,0,0,0,GB2312_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
    f_t20  = CreateFontW(24,0,0,0,FW_SEMIBOLD,0,0,0,GB2312_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
    f_t16  = CreateFontW(19,0,0,0,FW_NORMAL,0,0,0,GB2312_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
    f_t13  = CreateFontW(15,0,0,0,FW_NORMAL,0,0,0,GB2312_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
}
static void txt(HDC dc,int x,int y,const wchar_t*s,HFONT f,COLORREF c){
    HFONT of = (HFONT)SelectObject(dc,f);
    SetTextColor(dc,c); SetBkMode(dc,TRANSPARENT);
    TextOutW(dc,x,y,s,(int)wcslen(s));
    SelectObject(dc,of);
}
static void txtc(HDC dc,int cx,int y,const wchar_t*s,HFONT f,COLORREF c){
    HFONT of = (HFONT)SelectObject(dc,f);
    SetTextColor(dc,c); SetBkMode(dc,TRANSPARENT);
    { RECT rc = {0,y,W,y+90}; rc.left = (int)(cx-wcslen(s)*30); rc.right = (int)(cx+wcslen(s)*30);
      DrawTextW(dc,s,-1,&rc,DT_CENTER|DT_NOCLIP); }
    SelectObject(dc,of);
}

/* ============================================================
   场景绘制
   ============================================================ */
static double g_shakeX, g_shakeY;
static double ox(double x){ return x + g_shakeX; }
static double oy(double y){ return y + g_shakeY; }

/* 路面横带：d1..d2，横向 k1..k2（单位：路面半宽比） */
static void roadBand(HDC dc,double d1,double d2,double k1,double k2,COLORREF c){
    PR p1 = proj(d1), p2 = proj(d2);
    double w = ROAD_HALF/LANE_W;
    double xy[8];
    xy[0]=ox(CX+k1*w*LANE_W*p1.s); xy[1]=oy(p1.y);
    xy[2]=ox(CX+k2*w*LANE_W*p1.s); xy[3]=oy(p1.y);
    xy[4]=ox(CX+k2*w*LANE_W*p2.s); xy[5]=oy(p2.y);
    xy[6]=ox(CX+k1*w*LANE_W*p2.s); xy[7]=oy(p2.y);
    poly_d(dc,xy,4,c);
}
static void laneBand(HDC dc,double d1,double d2,double off1,double off2,COLORREF c){
    PR p1 = proj(d1), p2 = proj(d2);
    double xy[8];
    xy[0]=ox(laneX(off1,p1.s)); xy[1]=oy(p1.y);
    xy[2]=ox(laneX(off2,p1.s)); xy[3]=oy(p1.y);
    xy[4]=ox(laneX(off2,p2.s)); xy[5]=oy(p2.y);
    xy[6]=ox(laneX(off1,p2.s)); xy[7]=oy(p2.y);
    poly_d(dc,xy,4,c);
}

static void drawSky(HDC dc){
    int i;
    COLORREF c1 = RGB(16,10,38), c2 = RGB(52,22,64), c3 = RGB(112,42,74);
    for (i = 0; i < 22; i++){
        double t = i/21.0;
        COLORREF c = t < 0.6 ? mixc(c1,c2,t/0.6) : mixc(c2,c3,(t-0.6)/0.4);
        fill_r(dc, 0, (int)(HORIZON*i/22.0), (int)W, (int)(HORIZON/22.0)+1, c);
    }
    for (i = 0; i < 110; i++){
        double tw = 0.45 + 0.55*sin(G.t*G.star[i].sp + G.star[i].ph);
        int v = (int)(150 + 105*tw);
        int b = v + 8 > 255 ? 255 : v + 8;
        ell(dc, G.star[i].x, G.star[i].y, G.star[i].r, G.star[i].r, RGB(v,v,b));
    }
    {
        double mx = CX+150, my = 148;
        ell_a(dc, mx, my, 96, 96, RGB(240,220,180), 26);
        ell(dc, mx, my, 42, 42, RGB(245,231,200));
        ell(dc, mx-13, my-9, 9, 9, RGB(228,208,176));
        ell(dc, mx+12, my+10, 6.5, 6.5, RGB(230,212,182));
        ell(dc, mx+3, my-20, 4.5, 4.5, RGB(232,214,184));
    }
    {
        double xy[28*2];
        int n = 0;
        for (i = 0; i <= 24; i++){
            double x = W*i/24.0;
            double hgt = 26 + dhash(i*3.1)*54 + sin(i*0.9)*12;
            xy[n*2]=ox(x); xy[n*2+1]=oy(HORIZON-hgt); n++;
        }
        xy[n*2]=ox(W); xy[n*2+1]=oy(HORIZON);
        xy[n*2+2]=ox(0); xy[n*2+3]=oy(HORIZON);
        poly_d(dc,xy,n+2,RGB(38,24,60));
        n = 0;
        for (i = 0; i <= 24; i++){
            double x = W*i/24.0;
            double hgt = 14 + dhash(i*7.7+40)*30;
            xy[n*2]=ox(x); xy[n*2+1]=oy(HORIZON-hgt); n++;
        }
        xy[n*2]=ox(W); xy[n*2+1]=oy(HORIZON);
        xy[n*2+2]=ox(0); xy[n*2+3]=oy(HORIZON);
        poly_d(dc,xy,n+2,RGB(26,16,44));
    }
    fill_r_a(dc, 0, (int)(HORIZON-40), (int)W, 44, RGB(255,170,140), 26);
    fill_r_a(dc, 0, (int)HORIZON, (int)W, 30, RGB(255,190,150), 18);
}
static void drawFireflies(HDC dc){
    int i;
    for (i = 0; i < 16; i++){
        double tw = 0.5 + 0.5*sin(G.fly[i].ph*3.0);
        int v = (int)(120 + 135*tw);
        ell(dc, G.fly[i].x, G.fly[i].y, G.fly[i].r, G.fly[i].r, RGB(v,(int)(v*0.95),60));
    }
}
static void drawRoad(HDC dc){
    const int NB = 26;
    int i;
    COLORREF cf = RGB(62,38,66), cn = RGB(21,12,30);
    for (i = 0; i < NB; i++){
        double d1 = FAR_D - FAR_D*i/NB, d2 = FAR_D - FAR_D*(i+1)/NB;
        if (d2 < 2) d2 = 2;
        roadBand(dc, d2, d1, -1.35, 1.35, mixc(cf,cn,i/(double)(NB-1)));
    }
    /* 车道虚线 */
    {
        double offs[4] = {-1.5,-0.5,0.5,1.5};
        double phase = 90 - fmod(G.travel, 90);
        double d;
        for (i = 0; i < 4; i++){
            for (d = phase; d < FAR_D; d += 90){
                PR pf = proj(d);
                if (pf.s < 0.05) break;
                laneBand(dc, d+44, d, offs[i], offs[i],
                         mixc(RGB(243,207,122), RGB(21,12,30), dmin2(1, d/2400.0)*0.75));
            }
        }
    }
    /* 路缘边线 */
    for (i = -1; i <= 1; i += 2){
        double kk = i * (ROAD_HALF/LANE_W);
        laneBand(dc, FAR_D, 0, kk, kk - i*0.02, RGB(150,122,74));
        laneBand(dc, FAR_D, 0, kk - i*0.05, kk - i*0.07, RGB(80,58,104));
    }
    /* 路缘石柱 + 松树 */
    {
        double spacing = 170;
        long base = (long)(G.travel / spacing);
        int k;
        for (k = 6; k >= -1; k--){
            long wi = base + k;
            double d = (wi+1)*spacing - G.travel;
            PR pf;
            if (d < 2 || d > FAR_D) continue;
            pf = proj(d);
            {
                int sd;
                for (sd = -1; sd <= 1; sd += 2){
                    double x = CX + sd*(ROAD_HALF+30)*pf.s;
                    double bw = 11*pf.s, bh = 34*pf.s;
                    fill_r(dc,(int)(x-bw/2),(int)(pf.y-bh),(int)bw,(int)bh,RGB(43,26,61));
                    fill_r(dc,(int)(x-bw/2),(int)(pf.y-bh),(int)bw,(int)(4*pf.s),
                           dhash(wi*1.7)>0.6 ? RGB(243,207,122) : RGB(154,107,216));
                }
                for (sd = -1; sd <= 1; sd += 2){
                    double lv = 1.55 + dhash(wi*2.3+sd*13)*0.75;
                    double x = CX + sd*lv*LANE_W*pf.s;
                    double th = (150 + dhash(wi*3.9+sd)*110)*pf.s;
                    double tw2 = th*0.42;
                    double xy[6];
                    xy[0]=ox(x); xy[1]=oy(pf.y-th);
                    xy[2]=ox(x+tw2); xy[3]=oy(pf.y);
                    xy[4]=ox(x-tw2); xy[5]=oy(pf.y);
                    poly_d(dc,xy,3,RGB(21,13,38));
                    fill_r(dc,(int)(x-3*pf.s),(int)(pf.y-8*pf.s),(int)(6*pf.s),(int)(10*pf.s),RGB(14,8,26));
                }
            }
        }
    }
}

/* ---------- 障碍 ---------- */
static void drawObst(HDC dc, const Obst *o){
    PR pr = proj(o->d);
    double s = pr.s, x, y = pr.y;
    const Kind *k = &KINDS[o->kind];
    if (pr.s < 0.015) return;
    x = laneX(o->lane, s);
    if (x < -240 || x > W+240) return;

    if (o->kind != K_SLAB)
        ell_a(dc, x, y+5*s, k->w*0.54*s, 15*s, RGB(7,3,14), 92);

    switch (o->kind){
    case K_ROCK: {
        double b[10];
        b[0]=ox(x-70*s); b[1]=oy(y);
        b[2]=ox(x-56*s); b[3]=oy(y-70*s);
        b[4]=ox(x-10*s); b[5]=oy(y-82*s);
        b[6]=ox(x+48*s); b[7]=oy(y-64*s);
        b[8]=ox(x+66*s); b[9]=oy(y);
        poly_d(dc,b,5,RGB(96,84,116));
        ell(dc, x-10*s, y-52*s, 24*s, 16*s, RGB(126,112,150));
        ell(dc, x+20*s, y-24*s, 16*s, 10*s, RGB(72,62,92));
        break; }
    case K_CRATE: {
        double hw = 60*s, hh = 150*s;
        double bx = x-hw, by = y-hh;
        fill_r(dc,(int)bx,(int)by,(int)(hw*2),(int)hh,RGB(94,62,36));
        fill_r(dc,(int)bx,(int)by,(int)(hw*2),(int)(10*s),RGB(243,207,122));
        seg(dc,bx+2,by+2,x+hw-2,y-hh+2,3.0,RGB(60,38,20));
        seg(dc,x+hw-2,by+2,bx+2,y-hh+2,3.0,RGB(60,38,20));
        break; }
    case K_CRYSTAL: {
        double b[8];
        b[0]=ox(x);      b[1]=oy(y-170*s);
        b[2]=ox(x+42*s); b[3]=oy(y-100*s);
        b[4]=ox(x);      b[5]=oy(y);
        b[6]=ox(x-42*s); b[7]=oy(y-100*s);
        poly_d(dc,b,4,RGB(120,70,180));
        ell(dc, x-12*s, y-110*s, 8*s, 22*s, RGB(190,140,240));
        break; }
    case K_SLAB: {
        double hw = 98*s;
        double top = y-210*s, bot = y-56*s;
        double bx = x-hw;
        fill_r(dc,(int)bx,(int)top,(int)(hw*2),(int)(bot-top),RGB(70,54,100));
        fill_r(dc,(int)bx,(int)top,(int)(hw*2),(int)(8*s),RGB(243,207,122));
        fill_r(dc,(int)bx,(int)(top+(bot-top)/2),(int)(hw*2),(int)dmax2(1,3*s),RGB(48,36,74));
        seg(dc,x-hw*0.5,top,x-hw*0.5,bot,2.0,RGB(48,36,74));
        seg(dc,x+hw*0.5,top,x+hw*0.5,bot,2.0,RGB(48,36,74));
        break; }
    case K_SAW: {
        int i;
        double cy = y - 78*s, rr = 76*s;
        fill_r(dc,(int)(x-90*s),(int)(y-10*s),(int)(180*s),(int)(12*s),RGB(10,5,18));
        for (i = 0; i < 12; i++){
            double a0 = o->t*6 + i*TAU/12, a1 = a0+TAU/24;
            double t1[6];
            t1[0]=ox(x+cos(a0)*rr);      t1[1]=oy(cy+sin(a0)*rr);
            t1[2]=ox(x+cos(a1)*rr*1.16); t1[3]=oy(cy+sin(a1)*rr*1.16);
            t1[4]=ox(x+cos(a1)*rr*0.86); t1[5]=oy(cy+sin(a1)*rr*0.86);
            poly_d(dc,t1,3,RGB(150,140,165));
        }
        ell(dc, x, cy, rr, rr, RGB(108,98,128));
        ell(dc, x, cy, rr*0.72, rr*0.72, RGB(84,74,104));
        {
            HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,4*s),RGB(243,207,122));
            HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
            SelectObject(dc,p);
            Arc(dc,(int)(x-rr*0.6),(int)(cy-rr*0.6),(int)(x+rr*0.6),(int)(cy+rr*0.6),0,0,300,300);
            SelectObject(dc,ob); DeleteObject(p);
        }
        ell(dc, x, cy, 20*s, 20*s, RGB(200,60,80));
        ell(dc, x-6*s, cy-6*s, 7*s, 7*s, RGB(255,130,130));
        break; }
    case K_GUST: {
        int i;
        double cy = y - 75*s;
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,3.4*s),RGB(127,227,242));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        for (i = 0; i < 3; i++){
            double rr = (54 + i*16)*s;
            Arc(dc,(int)(x-rr),(int)(cy-rr*0.42),(int)(x+rr),(int)(cy+rr*0.42),0,0,900,900);
        }
        SelectObject(dc,ob); DeleteObject(p);
        ell_a(dc, x, cy, 60*s, 34*s, RGB(127,227,242), 50);
        {
            double d0[6], d1[6];
            d0[0]=ox(x); d0[1]=oy(cy-26*s);
            d0[2]=ox(x+14*s); d0[3]=oy(cy);
            d0[4]=ox(x); d0[5]=oy(cy+26*s);
            poly_d(dc,d0,3,RGB(200,245,252));
            d1[0]=ox(x); d1[1]=oy(cy-26*s);
            d1[2]=ox(x-14*s); d1[3]=oy(cy);
            d1[4]=ox(x); d1[5]=oy(cy+26*s);
            poly_d(dc,d1,3,RGB(160,235,248));
        }
        break; }
    case K_WALL: {
        double xc = laneX(o->lane + 0.5, s);
        double hw = 170*s, hh = 150*s;
        double bx = xc-hw, by = y-hh*2;
        int i2, rows = 4;
        fill_r(dc,(int)bx,(int)by,(int)(hw*2),(int)(hh*2),RGB(66,50,96));
        for (i2 = 1; i2 <= rows; i2++)
            fill_r(dc,(int)bx,(int)(by+hh*2*i2/rows),(int)(hw*2),(int)dmax2(1,2*s),RGB(46,34,72));
        fill_r(dc,(int)bx,(int)by,(int)(hw*2),(int)(6*s),RGB(243,207,122));
        {
            double d0[8];
            d0[0]=ox(xc);      d0[1]=oy(y-hh*1.35);
            d0[2]=ox(xc+22*s); d0[3]=oy(y-hh);
            d0[4]=ox(xc);      d0[5]=oy(y-hh*0.65);
            d0[6]=ox(xc-22*s); d0[7]=oy(y-hh);
            poly_d(dc,d0,4,RGB(200,60,80));
        }
        ell(dc, xc-hw*0.8, by+8*s, 9*s, 9*s, RGB(255,190,110));
        ell(dc, xc+hw*0.8, by+8*s, 9*s, 9*s, RGB(255,190,110));
        break; }
    }
}

/* ---------- 拾取物 ---------- */
static void drawPick(HDC dc, const Pick *k){
    PR pr = proj(k->d);
    double s = pr.s, x, y;
    if (pr.s < 0.02) return;
    x = laneX(k->lane, s);
    y = pr.y - (k->air ? 150 : 46)*s + sin(k->ph)*5*s;
    if (x < -80 || x > W+80) return;

    if (k->type == 0){
        ell(dc, x, y, 14*s, 14*s, RGB(212,160,52));
        ell(dc, x, y, 10.5*s, 10.5*s, RGB(243,207,122));
        ell_a(dc, x-4*s, y-4*s, 4*s, 3*s, RGB(255,240,200), 190);
    } else if (k->type == 1){
        ell(dc, x-6*s, y-5*s, 8*s, 8*s, RGB(255,92,138));
        ell(dc, x+6*s, y-5*s, 8*s, 8*s, RGB(255,92,138));
        {
            double b[6];
            b[0]=ox(x-13*s); b[1]=oy(y-2*s);
            b[2]=ox(x+13*s); b[3]=oy(y-2*s);
            b[4]=ox(x);      b[5]=oy(y+14*s);
            poly_d(dc,b,3,RGB(255,92,138));
        }
    } else if (k->type == 2){
        double b[8];
        b[0]=ox(x);      b[1]=oy(y-15*s);
        b[2]=ox(x+11*s); b[3]=oy(y-9*s);
        b[4]=ox(x+9*s);  b[5]=oy(y+8*s);
        b[6]=ox(x);      b[7]=oy(y+15*s);
        poly_d(dc,b,4,RGB(120,220,255));
        seg(dc,x,y-8*s,x,y+7*s,dmax2(1,2*s),RGB(230,250,255));
    } else if (k->type == 3){
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(2,6*s),RGB(235,80,140));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        Arc(dc,(int)(x-11*s),(int)(y-11*s),(int)(x+11*s),(int)(y+11*s),0,0,1800,1800);
        SelectObject(dc,ob); DeleteObject(p);
        fill_r(dc,(int)(x-11*s),(int)y,(int)dmax2(2,4*s),(int)(7*s),RGB(240,240,240));
        fill_r(dc,(int)(x+7*s),(int)y,(int)dmax2(2,4*s),(int)(7*s),RGB(240,240,240));
    } else if (k->type == 4){
        ell(dc, x, y, 14*s, 14*s, RGB(255,190,80));
        {
            double b[8];
            b[0]=ox(x+3*s); b[1]=oy(y-10*s);
            b[2]=ox(x-5*s); b[3]=oy(y+1*s);
            b[4]=ox(x+0*s); b[5]=oy(y+1*s);
            b[6]=ox(x-3*s); b[7]=oy(y+10*s);
            poly_l(dc,b,4,dmax2(1.5,2.6*s),RGB(255,245,210));
        }
    } else {
        ell(dc, x, y, 14*s, 14*s, RGB(212,160,52));
        ell(dc, x, y, 11*s, 11*s, RGB(243,207,122));
        {
            HFONT of = (HFONT)SelectObject(dc,f_t13);
            SetTextColor(dc,RGB(120,80,20)); SetBkMode(dc,TRANSPARENT);
            TextOutW(dc,(int)(x-9*s),(int)(y-8*s),L"x2",2);
            SelectObject(dc,of);
        }
    }
}

/* ---------- 箭 ---------- */
static void drawArrowW(HDC dc, const Arrow *a){
    PR pr = proj(a->d);
    double s = pr.s, x, y;
    double b[10];
    if (pr.s < 0.02) return;
    x = laneX(a->lane, s); y = pr.y - 74*s;
    fill_r_a(dc,(int)(x-9*s),(int)(y-58*s),(int)(18*s),(int)(102*s),RGB(150,232,248),
             (int)dclamp(a->life*2.2*110,0,120));
    b[0]=ox(x);     b[1]=oy(y-58*s);
    b[2]=ox(x+9*s); b[3]=oy(y-8*s);
    b[4]=ox(x+6*s); b[5]=oy(y+44*s);
    b[6]=ox(x-6*s); b[7]=oy(y+44*s);
    b[8]=ox(x-9*s); b[9]=oy(y-8*s);
    poly_d(dc,b,5,mixc(RGB(30,20,50),RGB(225,250,255),dclamp(a->life*2.2,0,1)));
    seg(dc,x,y+22*s,x,y-22*s,dmax2(1,3.5*s),RGB(174,240,250));
    {
        double t0[6];
        t0[0]=ox(x);     t0[1]=oy(y-42*s);
        t0[2]=ox(x+8*s); t0[3]=oy(y-18*s);
        t0[4]=ox(x-8*s); t0[5]=oy(y-18*s);
        poly_d(dc,t0,3,RGB(238,252,255));
    }
}

/* ---------- 局部坐标辅助（角色绘制用） ---------- */
static double g_ox, g_oy, g_os;
static double LX(double vx){ return ox(g_ox + vx*g_os); }
static double LY(double vy){ return oy(g_oy + vy*g_os); }
static void lpoly(HDC dc,const double *xy,int n,COLORREF c){
    double t[48]; int i;
    for (i = 0; i < n*2 && i < 48; i += 2){ t[i]=LX(xy[i]); t[i+1]=LY(xy[i+1]); }
    poly_d(dc,t,n,c);
}
static void lseg(HDC dc,double x1,double y1,double x2,double y2,double w,COLORREF c){
    seg(dc,LX(x1),LY(y1),LX(x2),LY(y2),w*g_os,c);
}
static void lell(HDC dc,double cx,double cy,double rx,double ry,COLORREF c){
    ell(dc,LX(cx),LY(cy),rx*g_os,ry*g_os,c);
}
static void lrect(HDC dc,double x,double y,double w,double h,COLORREF c){
    fill_r(dc,(int)LX(x),(int)LY(y),(int)(w*g_os),(int)(h*g_os),c);
}

/* ---------- 宫本武藏（地狱之眼，背面） ---------- */
static void drawMiyamoto(HDC dc,double px,double py,double sc,double rage){
    double ph = CH.runPhase;
    double sw1 = sin(ph), sw2 = sin(ph+PI2);
    double bob = fabs(sin(ph))*3;
    double fl, aL, aR, exL, eyL, exR, eyR;
    double t = G.t, rot, bglow, hx, hy, tipx, tipy, gripx, gripy;
    int sd, i;

    g_ox = px; g_oy = py - bob*sc; g_os = sc;

    /* 杀气紫雾 */
    ell_a(dc, px, py-112*sc, 108*sc, 152*sc, RGB(120,60,190),
          (int)dmin2(255,(26+rage*44)*sc));
    ell_a(dc, px, py+4*sc, 58*sc, 16*sc, RGB(5,2,9), 87);

    /* 腿 */
    for (sd = 0; sd < 2; sd++){
        double sw = sd ? sw2 : sw1;
        double x = sd ? 14 : -14;
        double up = dmax2(0,sw), footX = x + sw*12, footY = -3 - up*30;
        double b[8];
        b[0]=-12+x; b[1]=-106; b[2]=12+x; b[3]=-106;
        b[4]=12+footX; b[5]=footY+4; b[6]=-12+footX; b[7]=footY+4;
        lpoly(dc,b,4,RGB(29,21,48));
        lseg(dc,x,-98,footX,footY+10,2.0,RGB(60,48,90));
        lell(dc, footX, footY+4, 11.5, 6, RGB(12,8,22));
        lrect(dc, footX-9, footY+1.5, 18, 2.2, RGB(200,41,58));
    }

    /* 羽织下摆 */
    fl = sin(ph*0.9)*6;
    {
        double b[8];
        b[0]=-29; b[1]=-184; b[2]=29; b[3]=-184;
        b[4]=45+fl; b[5]=-74; b[6]=-45+fl; b[7]=-74;
        lpoly(dc,b,4,RGB(44,30,78));
        lseg(dc,-29,-184,29,-184,2.4,RGB(138,92,224));
        lseg(dc,-45+fl,-74,45+fl,-74,2.0,RGB(60,40,100));
    }
    /* 腰带 */
    lrect(dc,-28,-124,56,13,RGB(122,21,38));
    lrect(dc,-28,-124,56,3,RGB(255,140,130));
    lrect(dc,-7,-111,12,20,RGB(92,14,28));
    /* 躯干 + 胸甲 */
    {
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(58,42,96));
        rc.left=(int)LX(-27); rc.top=(int)LY(-190);
        rc.right=(int)LX(27); rc.bottom=(int)LY(-104);
        SelectObject(dc,br);
        RoundRect(dc,rc.left,rc.top,rc.right,rc.bottom,(int)(30*sc),(int)(30*sc));
        DeleteObject(br);
        br = CreateSolidBrush(RGB(92,70,144));
        rc.left=(int)LX(-22); rc.top=(int)LY(-184);
        rc.right=(int)LX(22); rc.bottom=(int)LY(-122);
        SelectObject(dc,br);
        RoundRect(dc,rc.left,rc.top,rc.right,rc.bottom,(int)(22*sc),(int)(22*sc));
        DeleteObject(br);
        {
            HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,1.6*sc),RGB(196,160,255));
            HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
            SelectObject(dc,p);
            Ellipse(dc,(int)LX(-22),(int)LY(-184),(int)LX(22),(int)LY(-122));
            SelectObject(dc,ob); DeleteObject(p);
        }
    }
    /* 胸甲红绳 X + 紫纹 */
    lseg(dc,-15,-178,15,-152,2.6,RGB(200,41,58));
    lseg(dc,15,-178,-15,-152,2.6,RGB(200,41,58));
    if (rage > 0.15){
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,2*sc),RGB(138,92,224));
        SelectObject(dc,p);
        MoveToEx(dc,(int)LX(-8),(int)LY(-170),NULL);
        LineTo(dc,(int)LX(0),(int)LY(-156)); LineTo(dc,(int)LX(8),(int)LY(-170));
        MoveToEx(dc,(int)LX(0),(int)LY(-156),NULL); LineTo(dc,(int)LX(0),(int)LY(-140));
        DeleteObject(p);
    }
    /* 肩甲 + 骨刺 */
    for (sd = -1; sd <= 1; sd += 2){
        double b[8], b3[6];
        b[0]=sd*17; b[1]=-197; b[2]=sd*43; b[3]=-190;
        b[4]=sd*41; b[5]=-164; b[6]=sd*21; b[7]=-169;
        lpoly(dc,b,4,RGB(76,58,120));
        lseg(dc,sd*22,-189,sd*40,-184,2.0,RGB(138,92,224));
        b3[0]=sd*38; b3[1]=-192; b3[2]=sd*50; b3[3]=-206; b3[4]=sd*44; b3[5]=-184;
        lpoly(dc,b3,3,RGB(230,217,196));
    }
    /* 刀鞘 */
    lrect(dc,-31,-118,10,74,RGB(20,12,36));
    lrect(dc,-31,-56,10,7,RGB(74,58,114));
    lrect(dc,-32,-114,12,4,RGB(138,111,208));
    /* 手臂 */
    aL = sin(ph+PI2)*0.8;
    aR = 0.40 + sin(ph)*0.22;
    exL = -28 - (6 + fabs(aL)*9); eyL = -138 + dmax2(0,aL)*6;
    seg(dc,LX(-28),LY(-182),LX(exL),LY(eyL),16*sc,RGB(36,26,60));
    lell(dc, exL, eyL-4, 9, 6, RGB(58,44,88));
    lell(dc, exL, eyL+3, 6.2, 6.2, RGB(217,183,156));
    exR = 28 + (6 + fabs(aR)*9); eyR = -138 + dmax2(0,aR)*6;
    seg(dc,LX(28),LY(-182),LX(exR),LY(eyR),16*sc,RGB(36,26,60));
    lell(dc, exR, eyR-4, 9, 6, RGB(58,44,88));
    lell(dc, exR, eyR+3, 6.2, 6.2, RGB(217,183,156));

    /* 刀（从右手沿旋转方向伸出） */
    rot = 0.44 - CH.lunge*0.16;
    bglow = 0.30 + rage*0.40 + sin(t*5)*0.06;
    hx = LX(exR); hy = LY(eyR+3);
    tipx  = hx + 118*sin(rot)*sc;  tipy  = hy - 118*cos(rot)*sc;
    gripx = hx - 26*sin(rot)*sc;   gripy = hy + 26*cos(rot)*sc;
    seg(dc, hx, hy, tipx, tipy, 13*sc, mixc(RGB(80,10,25),RGB(255,90,74),bglow*0.5));
    seg(dc, hx, hy, tipx, tipy, 6*sc,  mixc(RGB(200,40,60),RGB(255,160,120),bglow));
    seg(dc, hx, hy, tipx, tipy, 4*sc, RGB(255,120,100));
    seg(dc, hx, hy, tipx, tipy, 1.6*sc, RGB(255,238,225));
    lell(dc, exR, eyR+2, 9.5, 3.4, RGB(232,178,74));
    seg(dc, hx, hy, gripx, gripy, 7*sc, RGB(18,10,30));
    seg(dc, hx, hy+4*sc, gripx, gripy, 2.2*sc, RGB(200,41,58));

    /* 头：兜鍪 + 双角 */
    lell(dc, 0, -212, 19.5, 21, RGB(36,26,66));
    {
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,1.8*sc),RGB(138,92,224));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        Ellipse(dc,(int)LX(-19.5),(int)LY(-233),(int)LX(19.5),(int)LY(-191));
        SelectObject(dc,ob); DeleteObject(p);
    }
    for (sd = -1; sd <= 1; sd += 2){
        double b[10];
        b[0]=sd*12; b[1]=-224;
        b[2]=sd*24; b[3]=-236;
        b[4]=sd*27; b[5]=-254;
        b[6]=sd*30; b[7]=-230;
        b[8]=sd*13; b[9]=-216;
        lpoly(dc,b,5,RGB(230,217,196));
        lseg(dc,sd*15,-221,sd*25.5,-247,1.4,RGB(60,40,90));
    }
    lseg(dc,-13,-221,13,-221,2.6,RGB(200,41,58));
    lrect(dc,-4,-234,8,8,RGB(230,217,196));
    {
        double b[8];
        b[0]=-10; b[1]=-196; b[2]=10; b[3]=-196;
        b[4]=7; b[5]=-184; b[6]=-7; b[7]=-184;
        lpoly(dc,b,4,RGB(23,16,42));
    }
    /* 近身杀气弧线 */
    if (rage > 0.3){
        HPEN p = CreatePen(PS_GEOMETRIC,2,RGB(170,90,240));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        for (i = 0; i < 3; i++){
            double rr = (66+i*16)*sc;
            Arc(dc,(int)(px-rr),(int)(oy(py-122*sc)-rr),(int)(px+rr),(int)(oy(py-122*sc)+rr),
                (int)(cos(t*1.6+i*2.1)*57*sc+px),(int)(oy(py-122*sc)+sin(t*1.6+i*2.1)*57*sc),
                (int)(cos(t*1.6+i*2.1+0.65)*57*sc+px),(int)(oy(py-122*sc)+sin(t*1.6+i*2.1+0.65)*57*sc));
        }
        SelectObject(dc,ob); DeleteObject(p);
    }
    (void)sw1; (void)sw2; (void)bob;
}

/* ---------- 伽罗（太华，背面） ---------- */
static void drawGaro(HDC dc,double px,double py,double sc){
    double ph = P.runPhase;
    double sw1 = sin(ph), sw2 = sin(ph+PI2);
    double bob = P.onGround ? fabs(sin(ph))*2.5 : 0;
    int air = !P.onGround;
    double hs, csw, sk, rb, armSw;
    int sd;

    g_ox = px; g_oy = py - bob*sc; g_os = sc;

    /* 背光 */
    ell_a(dc, px, py-100*sc, 96*sc, 136*sc, RGB(150,225,245), 36);

    /* 腿 */
    for (sd = 0; sd < 2; sd++){
        double sw = sd ? sw2 : sw1;
        double x = sd ? 13 : -13;
        double up = air ? 0.72 : dmax2(0,sw);
        double kneeY = -116 + 58 - up*14;
        double footY = air ? -50 : (-6 - up*32);
        double kneeX = x + (air ? (x<0?-5:5) : sw*4);
        double footX = x + (air ? (x<0?-3:3) : sw*8);
        lseg(dc, x, -116, kneeX, kneeY, 20, RGB(36,54,92));
        lseg(dc, kneeX, kneeY, footX, footY, 17, RGB(22,35,63));
        lell(dc, footX, footY+4, 11, 7, RGB(14,22,38));
        lrect(dc, footX-9, footY+0.5, 18, 2.6, RGB(127,227,242));
    }
    /* 披风 */
    csw = air ? 16 : sin(ph*0.8+0.6)*9;
    {
        double b[8];
        b[0]=-30; b[1]=-180; b[2]=30; b[3]=-180;
        b[4]=44+csw; b[5]=-92; b[6]=-44+csw; b[7]=-92;
        lpoly(dc,b,4,RGB(30,60,104));
        lseg(dc,-30,-180,30,-180,2.0,RGB(127,227,242));
    }
    /* 裙摆（白→蓝） */
    sk = air ? 9 : sin(ph*0.95)*5;
    {
        double b[8];
        b[0]=-27; b[1]=-124; b[2]=27; b[3]=-124;
        b[4]=41+sk; b[5]=-62; b[6]=-41+sk; b[7]=-62;
        lpoly(dc,b,4,RGB(180,205,228));
        lseg(dc,-41+sk,-62,41+sk,-62,2.6,RGB(127,227,242));
        lseg(dc,-16,-118,-18,-66,1.6,RGB(127,227,242));
        lseg(dc,16,-118,18,-66,1.6,RGB(127,227,242));
    }
    /* 躯干 */
    {
        RECT rc; HBRUSH br;
        rc.left=(int)LX(-23); rc.top=(int)LY(-182);
        rc.right=(int)LX(23); rc.bottom=(int)LY(-118);
        br = CreateSolidBrush(RGB(36,83,126));
        SelectObject(dc,br);
        RoundRect(dc,rc.left,rc.top,rc.right,rc.bottom,(int)(26*sc),(int)(26*sc));
        DeleteObject(br);
    }
    /* 肩甲（白玉） */
    for (sd = -1; sd <= 1; sd += 2)
        lell(dc, sd*25, -176, 13, 10, RGB(220,238,246));
    /* 腰带（青玉） */
    lrect(dc,-26,-128,52,10,RGB(127,227,242));
    lrect(dc,-26,-128,52,2.4,RGB(240,252,255));
    lell(dc, 0, -123, 5.4, 5.4, RGB(29,92,138));
    /* 手臂 */
    armSw = air ? -0.55 : sw1*0.6;
    for (sd = -1; sd <= 1; sd += 2){
        double x0 = sd*25, dir = sd;
        double sw = sd > 0 ? -armSw : armSw;
        double ex = x0 + dir*(7 + sw*9);
        double ey = -174 + 42;
        lseg(dc, x0, -174, ex, ey, 13, RGB(44,90,142));
        lell(dc, ex, ey-4, 7.5, 3.4, RGB(127,227,242));
        lell(dc, ex, ey+3, 6, 6, RGB(247,220,198));
    }
    /* 马尾（银白） */
    hs = air ? 16 : sin(ph*0.85+0.4)*11;
    {
        double b[8];
        b[0]=-15; b[1]=-208; b[2]=15; b[3]=-208;
        b[4]=13+hs; b[5]=-116; b[6]=-13+hs; b[7]=-116;
        lpoly(dc,b,4,RGB(196,213,232));
        lseg(dc,-14,-206,-12+hs,-118,2.4,RGB(70,100,145));
        lseg(dc,14,-206,12+hs,-118,2.4,RGB(70,100,145));
        lseg(dc,-7,-202,-6+hs*0.8,-124,2.0,RGB(255,255,255));
        lseg(dc,7,-202,6+hs*0.8,-124,2.0,RGB(127,227,242));
    }
    /* 头 + 发冠 */
    lell(dc, 0, -208, 19, 21, RGB(221,230,242));
    {
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,2*sc),RGB(70,100,145));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        Ellipse(dc,(int)LX(-19),(int)LY(-229),(int)LX(19),(int)LY(-187));
        SelectObject(dc,ob); DeleteObject(p);
    }
    /* 发带 + 飘带 */
    rb = air ? 12 : sin(ph*1.1+0.3)*7;
    lseg(dc,-19,-215,19,-215,6.0,RGB(127,227,242));
    lseg(dc,16,-215,58+rb,-204+rb,4.0,RGB(200,242,252));
    lseg(dc,16,-213,52+rb*0.9,-190+rb*0.8,2.6,RGB(127,227,242));
    /* 头冠（三尖银冠 + 青玉珠） */
    for (sd = -1; sd <= 1; sd += 2){
        double b[6];
        b[0]=sd*7; b[1]=-228; b[2]=sd*7+3.4*sd; b[3]=-220; b[4]=sd*7-3.4*sd; b[5]=-220;
        (void)b;
    }
    {
        double b[18];
        int i2;
        for (i2 = 0; i2 < 3; i2++){
            double dx = -7 + i2*7;
            b[i2*6+0]=dx;     b[i2*6+1]=-228;
            b[i2*6+2]=dx+3.4; b[i2*6+3]=-220;
            b[i2*6+4]=dx-3.4; b[i2*6+5]=-220;
        }
        lpoly(dc,b,9,RGB(232,242,248));
    }
    lell(dc, 0, -221.5, 2.4, 2.4, RGB(47,156,192));
    /* 耳坠 */
    lell(dc, 17, -200, 2.4, 2.4, RGB(127,227,242));
    /* 太华巨弓（竖背，青蓝发光） */
    {
        double pulse = 0.75 + sin(G.t*2.6)*0.25;
        qcurve(dc, LX(-14),LY(-56), LX(26),LY(0), LX(-14),LY(56),
               14*sc, mixc(RGB(20,40,70), RGB(127,227,242), 0.35*pulse));
        qcurve(dc, LX(-14),LY(-56), LX(26),LY(0), LX(-14),LY(56),
               6*sc,  mixc(RGB(29,110,148), RGB(127,227,242), 0.55+0.3*pulse));
        qcurve(dc, LX(-14),LY(-56), LX(26),LY(0), LX(-14),LY(56),
               2.4*sc, RGB(234,252,255));
        lseg(dc,-14,-56,-14,56,1.8,RGB(215,248,255));
        lell(dc,-14,-56,3.4,3.4,RGB(234,252,255));
        lell(dc,-14,56,3.4,3.4,RGB(234,252,255));
        lrect(dc,-9,-14,14,28,RGB(29,92,138));
        lrect(dc,-9,-6,14,2.2,RGB(127,227,242));
        lrect(dc,-9,3.4,14,2.2,RGB(127,227,242));
        lell(dc,4,0,3,3,RGB(234,252,255));
    }
    /* 箭袋 */
    lrect(dc,18,-140,20,34,RGB(22,41,74));
    lseg(dc,18,-140,38,-140,1.8,RGB(127,227,242));
    lrect(dc,18,-110,20,3,RGB(127,227,242));
    for (sd = -1; sd <= 1; sd += 1){
        lseg(dc,23+sd*5.5,-124,24.2+sd*5.5,-140,2.2,RGB(159,196,232));
    }
    /* 射箭前摇 */
    if (P.shootFlash > 0){
        int al = (int)dclamp(P.shootFlash/0.18*190, 0, 190);
        ell_a(dc, LX(6), LY(-150), 72*sc, 72*sc, RGB(220,250,255), al);
    }
}

static void drawChaser(HDC dc){
    double p  = dclamp(CH.pressure,0,1);
    double e  = pow(p,0.8);
    double lg = CH.lunge;
    double scale = dlerp(0.44,0.86,e) + lg*0.05;
    double footY = dlerp(1014,936,e) - lg*8;
    double off   = CH.side * dlerp(0.76,0.42,e);
    double lane = CH.laneF + off;
    double x = dclamp(CX + (lane-1)*LANE_W*scale, 44, W-44);
    double rage = dclamp((CH.pressure-0.28)/0.72,0,1);
    if (G.state == ST_CAUGHT){
        double kk = dclamp(G.catchT/0.32,0,1);
        scale = dlerp(scale,1.02,kk);
        footY = dlerp(footY,884,kk);
        off = dlerp(off,0.08,kk);
        lane = CH.laneF + off;
        x = dclamp(CX + (lane-1)*LANE_W*scale, 44, W-44);
    }
    drawMiyamoto(dc, x, footY, scale, rage);
}

static void drawShieldBubble(HDC dc){
    PR pr = proj(PLAYER_D);
    double s = pr.s, x = laneX(P.laneF, s), y = pr.y - 104*s;
    if (P.shieldT <= 0) return;
    if (P.shieldT < 3 && (int)(P.shieldT*6) % 2 == 0) return;
    ell_a(dc, x, y, 62*s, 84*s, RGB(120,220,255), 36);
    {
        HPEN p = CreatePen(PS_DASH,(int)dmax2(1,2*s),RGB(150,230,255));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        Ellipse(dc,(int)(x-62*s),(int)(y-84*s),(int)(x+62*s),(int)(y+84*s));
        SelectObject(dc,ob); DeleteObject(p);
    }
}
static void drawDashAura(HDC dc){
    PR pr = proj(PLAYER_D);
    double s = pr.s, x = laneX(P.laneF, s), y = pr.y - 100*s;
    int i;
    double flick, low, a0;
    if (P.dashT <= 0) return;
    if (P.dashT < 1.0) low = P.dashT; else low = 1.0;
    flick = 0.8 + 0.2*sin(G.t*18);
    ell_a(dc, x, y, 96*s, 120*s, RGB(255,170,60), (int)(70*flick*low));
    ell_a(dc, x, y, 52*s, 76*s, RGB(255,220,150), (int)(60*flick*low));
    {
        HPEN p = CreatePen(PS_GEOMETRIC,(int)dmax2(1,3*s),RGB(255,200,110));
        HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
        SelectObject(dc,p);
        for (i = 0; i < 3; i++){
            double rr = 90*s;
            a0 = G.t*5 + i*2.1;
            Arc(dc,(int)(x-70*s),(int)(y-108*s),(int)(x+70*s),(int)(y+108*s),
                (int)(cos(a0)*rr),(int)(sin(a0)*rr*1.4),
                (int)(cos(a0+1.1)*rr),(int)(sin(a0+1.1)*rr*1.4));
        }
        SelectObject(dc,ob); DeleteObject(p);
    }
}

/* ---------- 粒子 / 文字 / 速度线 ---------- */
static void drawParticles(HDC dc){
    int i;
    for (i = 0; i < G.nPart; i++){
        Part *p = &G.part[i];
        int al = (int)dclamp(p->life/p->max*200, 0, 200);
        ell_a(dc, p->x, p->y, p->r, p->r, p->c, al);
    }
}
static void drawTexts(HDC dc){
    int i;
    for (i = 0; i < G.nText; i++){
        FText *t = &G.ftex[i];
        COLORREF c = t->life < 0.3 ? mixc(t->c, RGB(10,6,22), 1-t->life/0.3) : t->c;
        txtc(dc, (int)t->x, (int)t->y, t->s, f_t20, c);
    }
}
static void drawSpeedLines(HDC dc){
    double k = dclamp((G.speed-760)/780, 0, 1);
    int i;
    double cx = CX, cy = HORIZON+40;
    if (k <= 0.02 || G.state != ST_PLAYING) return;
    for (i = 0; i < 22; i++){
        double a = (i/22.0)*TAU + 0.13;
        double phase = fmod(G.t*2.6 + i*0.137, 1.0);
        double r0 = 210 + phase*420, r1 = r0 + 70 + k*90;
        COLORREF c = mixc(RGB(30,18,50), RGB(255,240,210), k*0.6);
        seg(dc, cx+cos(a)*r0*0.72, cy+sin(a)*r0, cx+cos(a)*r1*0.72, cy+sin(a)*r1, 2, c);
    }
}

/* ---------- HUD ---------- */
static void drawHud(HDC dc){
    wchar_t b[64];
    double cp = dclamp(CH.pressure,0,1);
    int i;
    COLORREF gold = RGB(243,207,122);

    swprintf(b,64,L"得分 %d",G.score);      txt(dc,16,14,b,f_t20,RGB(240,235,255));
    swprintf(b,64,L"距离 %dm",(int)(G.distance/10)); txt(dc,16,44,b,f_t16,RGB(200,195,225));
    swprintf(b,64,L"金币 %d",G.coins);      txt(dc,16,70,b,f_t16,gold);
    swprintf(b,64,L"最高 %d",G.best);       txt(dc,16,94,b,f_t16,RGB(150,145,175));

    {
        int danger = cp > 0.62 && (int)(G.t*4)%2 == 0;
        fill_r_a(dc, 14, 124, 174, 18, RGB(40,10,20), 150);
        fill_r(dc, 16, 126, (int)(cp*170), 14,
               danger ? RGB(255,80,60) : mixc(RGB(180,60,70),RGB(255,70,60),cp));
        txt(dc, 196, 122, L"追兵", f_t16, danger ? RGB(255,110,90) : RGB(210,170,180));
    }
    {
        struct { int on; double t, max; const wchar_t *s; COLORREF c; } bf[4] = {
            { P.shieldT > 0, P.shieldT, SHIELD_MAX, L"护盾", RGB(120,220,255) },
            { G.magnetT > 0, G.magnetT, MAGNET_MAX, L"磁石", RGB(255,150,190) },
            { P.dashT   > 0, P.dashT,   DASH_MAX,   L"冲刺", RGB(255,200,110) },
            { G.x2T     > 0, G.x2T,     COIN2_MAX,  L"x2",  RGB(255,220,120) },
        };
        int x = 16;
        for (i = 0; i < 4; i++){
            if (!bf[i].on) continue;
            fill_r_a(dc, x, 152, 62, 24, RGB(20,14,34), 170);
            txt(dc, x+8, 154, bf[i].s, f_t13, bf[i].c);
            fill_r(dc, x, 174, (int)(bf[i].t/bf[i].max*62), 2, bf[i].c);
            x += 70;
        }
    }
    {
        int cx = (int)W-52, cy = (int)H-52;
        COLORREF cd = P.shootCd > 0 ? RGB(90,80,110) : RGB(127,227,242);
        ell(dc, cx, cy, 30, 30, RGB(18,12,32));
        ell_a(dc, cx, cy, 30, 30, cd, 60);
        {
            HPEN p = CreatePen(PS_GEOMETRIC,2,cd);
            HBRUSH ob = (HBRUSH)SelectObject(dc,GetStockObject(NULL_BRUSH));
            SelectObject(dc,p);
            Ellipse(dc,cx-30,cy-30,cx+30,cy+30);
            SelectObject(dc,ob); DeleteObject(p);
        }
        txtc(dc, cx, cy-14, L"J", f_t20, P.shootCd > 0 ? RGB(150,145,170) : RGB(234,252,255));
    }
}

/* ---------- 结算/菜单浮层 ---------- */
static void drawOverlays(HDC dc){
    wchar_t b[80];
    if (G.state == ST_MENU){
        txtc(dc, (int)CX, 200, L"伽 罗 快 跑", f_big, RGB(233,241,249));
        txtc(dc, (int)CX, 286, L"太华疾影 · 宫本追击", f_t20, RGB(127,227,242));
        swprintf(b,80,L"最高分 %d",G.best);
        txtc(dc, (int)CX, 340, b, f_t16, RGB(243,207,122));
        txtc(dc, (int)CX, 420, L"←→ 换道   ↑/空格 跳跃   ↓ 滑铲", f_t16, RGB(210,205,230));
        txtc(dc, (int)CX, 450, L"J 射箭   P 暂停   R 重开", f_t16, RGB(210,205,230));
        txtc(dc, (int)CX, 500, L"撞到障碍会减速——宫本武藏会越咬越近", f_t16, RGB(255,150,140));
        txtc(dc, (int)CX, 530, L"被追上就输了；爱心可以把宫本甩开", f_t16, RGB(255,150,140));
        if ((int)(G.t*2)%2 == 0)
            txtc(dc, (int)CX, 610, L"按 空格 开始奔跑", f_mid, RGB(255,255,255));
    } else if (G.state == ST_OVER){
        if (G.caught) txtc(dc, (int)CX, 240, L"被 追 上", f_big, RGB(255,90,90));
        else txtc(dc, (int)CX, 240, G.score >= G.best ? L"新 纪 录" : L"力 竭", f_big, RGB(243,207,122));
        swprintf(b,80,L"得分 %d",G.score);        txtc(dc, (int)CX, 350, b, f_mid, RGB(240,235,255));
        swprintf(b,80,L"距离 %dm",(int)(G.distance/10)); txtc(dc, (int)CX, 402, b, f_t20, RGB(200,195,225));
        swprintf(b,80,L"金币 %d",G.coins);        txtc(dc, (int)CX, 440, b, f_t20, RGB(243,207,122));
        swprintf(b,80,L"最高分 %d",G.best);       txtc(dc, (int)CX, 480, b, f_t16, RGB(150,145,175));
        if ((int)(G.t*2)%2 == 0)
            txtc(dc, (int)CX, 560, L"按 空格 再来一局", f_mid, RGB(255,255,255));
    } else if (G.state == ST_PAUSED){
        txtc(dc, (int)CX, 400, L"暂 停", f_big, RGB(233,241,249));
        txtc(dc, (int)CX, 500, L"按 P 继续", f_t20, RGB(127,227,242));
    }
}

/* ---------- 渲染主流程 ---------- */
typedef struct { double d; void *p; int kind; } Item;
static void renderScene(HDC dc){
    Item items[336];
    int nItems = 0, i, j, playerDrawn = 0;
    double sx = 0, sy = 0;
    PR ppr = proj(PLAYER_D);

    if (G.shake > 0.4){ sx = frand(-G.shake,G.shake)*0.5; sy = frand(-G.shake,G.shake)*0.5; }
    g_shakeX = sx; g_shakeY = sy;

    drawSky(dc);
    drawRoad(dc);
    drawFireflies(dc);

    for (i = 0; i < G.nObst && nItems < 336; i++)
        if (!G.obst[i].dead){ items[nItems].d=G.obst[i].d; items[nItems].p=&G.obst[i]; items[nItems].kind=0; nItems++; }
    for (i = 0; i < G.nPick && nItems < 336; i++){
        items[nItems].d=G.pick[i].d; items[nItems].p=&G.pick[i]; items[nItems].kind=1; nItems++;
    }
    for (i = 0; i < G.nArr && nItems < 336; i++){
        items[nItems].d=G.arr[i].d; items[nItems].p=&G.arr[i]; items[nItems].kind=2; nItems++;
    }
    for (i = 1; i < nItems; i++){
        Item tmp = items[i];
        j = i-1;
        while (j >= 0 && items[j].d < tmp.d){ items[j+1]=items[j]; j--; }
        items[j+1] = tmp;
    }
    for (i = 0; i < nItems; i++){
        if (!playerDrawn && items[i].d < PLAYER_D){
            drawChaser(dc);
            drawGaro(dc, laneX(P.laneF, ppr.s), ppr.y, ppr.s);
            playerDrawn = 1;
        }
        if (items[i].kind == 0) drawObst(dc, (Obst*)items[i].p);
        else if (items[i].kind == 1) drawPick(dc, (Pick*)items[i].p);
        else drawArrowW(dc, (Arrow*)items[i].p);
    }
    if (!playerDrawn){
        drawChaser(dc);
        drawGaro(dc, laneX(P.laneF, ppr.s), ppr.y, ppr.s);
    }

    drawShieldBubble(dc);
    drawDashAura(dc);
    drawParticles(dc);
    drawTexts(dc);
    drawSpeedLines(dc);

    {
        double p = dclamp((CH.pressure-0.38)/0.62,0,1);
        if (p > 0.02){
            double pulse = 0.72 + 0.28*sin(G.t*(6.5+p*7));
            int al = (int)(p*pulse*90);
            fill_r_a(dc,0,0,(int)W,60,RGB(178,14,30),al);
            fill_r_a(dc,0,(int)H-60,(int)W,60,RGB(178,14,30),al);
            fill_r_a(dc,0,0,60,(int)H,RGB(178,14,30),al);
            fill_r_a(dc,(int)W-60,0,60,(int)H,RGB(178,14,30),al);
        }
    }
    if (G.flash > 0)
        fill_r_a(dc,0,0,(int)W,(int)H,
                 RGB(G.flashR,G.flashG,G.flashB),(int)(G.flash*87));
    if (G.state == ST_MENU || G.state == ST_OVER || G.state == ST_PAUSED)
        fill_r_a(dc,0,0,(int)W,(int)H,RGB(8,4,16),70);

    g_shakeX = g_shakeY = 0;
    drawHud(dc);
    drawOverlays(dc);
}

/* ============================================================
   窗口与主循环
   ============================================================ */
static HWND gWnd;
static HDC  gMemDC;
static HBITMAP gMemBmp;

static void doKeyDown(WPARAM vk){
    if (vk == VK_SPACE || vk == VK_UP || vk == VK_RETURN || vk == 'W'){
        if (G.state == ST_MENU || G.state == ST_OVER){ startGame(); return; }
        if (G.state == ST_PLAYING) tryJump();
        return;
    }
    if (vk == VK_LEFT || vk == 'A'){ moveLane(-1); return; }
    if (vk == VK_RIGHT || vk == 'D'){ moveLane(1); return; }
    if (vk == VK_DOWN || vk == 'S'){ slideHeld = 1; startSlide(); return; }
    if (vk == 'J' || vk == 'K' || vk == 'F'){ shoot(); return; }
    if (vk == 'P' || vk == VK_ESCAPE){ togglePause(); return; }
    if (vk == 'R' && (G.state == ST_PLAYING || G.state == ST_OVER)){ startGame(); return; }
}

static LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp){
    switch (m){
    case WM_KEYDOWN:
        if (!(lp & 0x40000000)) doKeyDown(wp);
        return 0;
    case WM_KEYUP:
        if (wp == VK_DOWN || wp == 'S') slideHeld = 0;
        return 0;
    case WM_LBUTTONDOWN:
        if (G.state == ST_MENU || G.state == ST_OVER) startGame();
        else if (G.state == ST_PLAYING) tryJump();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

#ifdef TEST_MAIN
#include <locale.h>
static void report(int frame){
    if (frame % 600 == 0)
        printf("t=%.1fs 状态=%d 距离=%d 压迫=%.2f 分数=%d 速度=%d\n",
               G.elapsed, G.state, (int)(G.distance/10), CH.pressure, G.score, (int)G.speed);
}
int main(void){
    int i;
    srand(7); loadBest(); buildStars(); resetGame(); startGame();
    for (i = 0; i < 60*120; i++){
        double dt = 1.0/60;
        /* 简单AI：随机换道跳铲射箭 */
        if (i % 37 == 0) moveLane(rand()%3 - 1);
        if (i % 53 == 0) tryJump();
        if (i % 91 == 0) startSlide();
        if (i % 47 == 0) shoot();
        update(dt);
        report(i);
        if (G.state == ST_OVER){ printf("== 结束 t=%.1f 距离=%d 分=%d 被追上=%d\n", G.elapsed, (int)(G.distance/10), G.score, G.caught); break; }
    }
    return 0;
}
#else
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmd, int show){
    WNDCLASSW wc;
    RECT rc;
    MSG msg;
    LARGE_INTEGER freq, tPrev, tNow;
    int run = 1;
    (void)hPrev; (void)cmd;
    msg.wParam = 0;

    srand((unsigned)time(NULL));
    loadBest();
    buildStars();
    makeFonts();
    resetGame();

    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"GaroRunnerC";
    RegisterClassW(&wc);

    rc.left = 0; rc.top = 0; rc.right = (int)W*3/4; rc.bottom = (int)H*3/4;
    AdjustWindowRect(&rc, WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX, FALSE);
    gWnd = CreateWindowW(L"GaroRunnerC", L"伽罗快跑 (C/Win32)",
        WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right-rc.left, rc.bottom-rc.top,
        NULL, NULL, hInst, NULL);

    {
        HDC wdc = GetDC(gWnd);
        gMemDC = CreateCompatibleDC(wdc);
        gMemBmp = CreateCompatibleBitmap(wdc, (int)W, (int)H);
        SelectObject(gMemDC, gMemBmp);
        SetBkMode(gMemDC, TRANSPARENT);
        ReleaseDC(gWnd, wdc);
    }
    ShowWindow(gWnd, show);

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tPrev);

    while (run){
        double dt;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)){
            if (msg.message == WM_QUIT){ run = 0; break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!run) break;

        QueryPerformanceCounter(&tNow);
        dt = (tNow.QuadPart - tPrev.QuadPart) / (double)freq.QuadPart;
        tPrev = tNow;
        if (dt > 0.05) dt = 0.05;
        if (dt < 0) dt = 0;

        if (G.state != ST_PAUSED) update(dt);
        renderScene(gMemDC);

        {
            HDC wdc = GetDC(gWnd);
            RECT rc2;
            GetClientRect(gWnd, &rc2);
            SetStretchBltMode(wdc, COLORONCOLOR);
            StretchBlt(wdc, 0, 0, rc2.right, rc2.bottom, gMemDC, 0, 0, (int)W, (int)H, SRCCOPY);
            ReleaseDC(gWnd, wdc);
        }
        Sleep(6);
    }
    return (int)msg.wParam;
}
#endif
