/* Player com MENU para PSP / PPSSPP
 * Musicas em ms0:/MUSIC (.mp3)
 * Menu: Cima/Baixo = mover | X = selecionar | O = voltar
 * Tocando: Cima/Baixo = volume | L/R = faixa anterior/proxima | O = parar
 */
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

PSP_MODULE_INFO("PSPPlayer", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

#define pr pspDebugScreenPrintf
#define MUSIC_DIR "ms0:/MUSIC"
#define MAX_FILES 256
#define MP3_BUF_SIZE (16 * 1024)
#define PCM_BUF_SIZE (16 * (1152 / 2))

#define C_TITLE  0xFF00FFFF  /* amarelo */
#define C_SEL    0xFF00FF00  /* verde   */
#define C_TEXT   0xFFFFFFFF
#define C_DIM    0xFF909090


/* Estrutura propria (mesmo layout do PSP) para funcionar em qualquer versao do SDK */
typedef struct {
    int   mp3StreamStart;
    int   unk0;
    int   mp3StreamEnd;
    int   unk1;
    void *mp3Buf;
    int   mp3BufSize;
    void *pcmBuf;
    int   pcmBufSize;
} Mp3Init;

enum { R_STOP, R_END, R_NEXT, R_PREV };
enum { REP_OFF, REP_ALL, REP_ONE };

static char files[MAX_FILES][256];
static int nfiles = 0;
static int running = 1;
static int volume = 0x6000;
static int repeat = REP_ALL;
static int shuffle = 0;

static unsigned char mp3Buf[MP3_BUF_SIZE] __attribute__((aligned(64)));
static short pcmBuf[PCM_BUF_SIZE] __attribute__((aligned(64)));

static unsigned int oldpad = 0;

/* ---------- sistema ---------- */
static int exit_cb(int a, int b, void *c) { running = 0; sceKernelExitGame(); return 0; }
static int cb_thread(SceSize args, void *argp) {
    int id = sceKernelCreateCallback("exit", exit_cb, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}
static void setup_callbacks(void) {
    int t = sceKernelCreateThread("cb", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
}

/* retorna botoes recem-pressionados */
static unsigned int pressed(void) {
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(&pad, 1);
    unsigned int p = pad.Buttons & ~oldpad;
    oldpad = pad.Buttons;
    return p;
}

static void title(const char *t) {
    pspDebugScreenSetXY(0, 0);
    pspDebugScreenSetTextColor(C_TITLE);
    pr("  ==============  %-28s  ==============\n\n", t);
    pspDebugScreenSetTextColor(C_TEXT);
}

static void item(int selected, const char *fmt, const char *val) {
    pspDebugScreenSetTextColor(selected ? C_SEL : C_TEXT);
    pr("   %s ", selected ? ">" : " ");
    pr(fmt, val);
    pr("\n");
    pspDebugScreenSetTextColor(C_TEXT);
}

static void footer(const char *msg) {
    pspDebugScreenSetXY(0, 32);
    pspDebugScreenSetTextColor(C_DIM);
    pr("  %-66s", msg);
    pspDebugScreenSetTextColor(C_TEXT);
}

/* ---------- arquivos ---------- */
static void scan_files(void) {
    SceIoDirent ent;
    int dir = sceIoDopen(MUSIC_DIR);
    nfiles = 0;
    if (dir < 0) return;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dir, &ent) > 0 && nfiles < MAX_FILES) {
        int len = strlen(ent.d_name);
        if (len > 4 && strcasecmp(ent.d_name + len - 4, ".mp3") == 0)
            snprintf(files[nfiles++], 256, "%s/%s", MUSIC_DIR, ent.d_name);
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dir);
}

static const char *base(int i) { return strrchr(files[i], '/') + 1; }

/* ---------- MP3 ---------- */
static int id3_size(SceUID fd) {
    unsigned char h[10];
    sceIoLseek32(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 10) == 10 && h[0] == 'I' && h[1] == 'D' && h[2] == '3')
        return 10 + ((h[6] << 21) | (h[7] << 14) | (h[8] << 7) | h[9]);
    return 0;
}

static int fill_stream(SceUID fd, int handle) {
    unsigned char *dst; SceInt32 towrite, srcpos;
    if (sceMp3GetInfoToAddStreamData(handle, &dst, &towrite, &srcpos) < 0) return -1;
    sceIoLseek32(fd, srcpos, PSP_SEEK_SET);
    int n = sceIoRead(fd, dst, towrite);
    if (n < 0) return -1;
    sceMp3NotifyAddStreamData(handle, n);
    return n;
}

static void draw_player(int idx, int secs) {
    title("TOCANDO");
    pr("   Faixa %d/%d\n\n", idx + 1, nfiles);
    pspDebugScreenSetTextColor(C_SEL);
    pr("   %-62.62s\n\n", base(idx));
    pspDebugScreenSetTextColor(C_TEXT);
    pr("   Tempo:  %02d:%02d\n", secs / 60, secs % 60);
    pr("   Volume: %3d%%   \n", volume * 100 / 0x8000);
    pr("   Repetir: %-8s  Aleatorio: %-3s\n",
       repeat == REP_OFF ? "Nao" : repeat == REP_ALL ? "Todas" : "Uma",
       shuffle ? "Sim" : "Nao");
    footer("Cima/Baixo: volume   L/R: anterior/proxima   O: parar");
}

static int play(int idx) {
    SceUID fd = sceIoOpen(files[idx], PSP_O_RDONLY, 0777);
    if (fd < 0) return R_END;
    int size = sceIoLseek32(fd, 0, PSP_SEEK_END);

    Mp3Init arg;
    memset(&arg, 0, sizeof(arg));
    arg.mp3StreamStart = id3_size(fd);
    arg.mp3StreamEnd = size;
    arg.mp3Buf = mp3Buf; arg.mp3BufSize = MP3_BUF_SIZE;
    arg.pcmBuf = pcmBuf; arg.pcmBufSize = sizeof(pcmBuf);

    int h = sceMp3ReserveMp3Handle((SceMp3InitArg *)&arg);
    if (h < 0) { sceIoClose(fd); return R_END; }
    fill_stream(fd, h);
    if (sceMp3Init(h) < 0) { sceMp3ReleaseMp3Handle(h); sceIoClose(fd); return R_END; }

    int rate = sceMp3GetSamplingRate(h);
    sceAudioSRCChReserve(sceMp3GetMaxOutputSample(h), rate, 2);

    int result = R_END, lastsec = -1;
    pspDebugScreenClear();
    draw_player(idx, 0);

    while (running) {
        unsigned int p = pressed();
        if (p & PSP_CTRL_CIRCLE)  { result = R_STOP; break; }
        if (p & PSP_CTRL_RTRIGGER){ result = R_NEXT; break; }
        if (p & PSP_CTRL_LTRIGGER){ result = R_PREV; break; }
        if (oldpad & PSP_CTRL_UP   && volume < 0x8000) volume += 0x200;
        if (oldpad & PSP_CTRL_DOWN && volume > 0)      volume -= 0x200;
        if (volume > 0x8000) volume = 0x8000;
        if (volume < 0) volume = 0;

        if (sceMp3CheckStreamDataNeeded(h) > 0) fill_stream(fd, h);
        short *pcm;
        int n = sceMp3Decode(h, &pcm);
        if (n <= 0) { result = R_END; break; }
        sceAudioSRCOutputBlocking(volume, pcm);

        int secs = sceMp3GetSumDecodedSample(h) / rate;
        if (secs != lastsec || (oldpad & (PSP_CTRL_UP | PSP_CTRL_DOWN))) {
            lastsec = secs;
            draw_player(idx, secs);
        }
    }

    sceAudioSRCChRelease();
    sceMp3ReleaseMp3Handle(h);
    sceIoClose(fd);
    pspDebugScreenClear();
    return result;
}

/* decide proxima faixa; -1 = parar */
static int next_track(int idx, int res) {
    if (res == R_STOP) return -1;
    if (res == R_PREV) return idx > 0 ? idx - 1 : nfiles - 1;
    if (res == R_NEXT) return idx < nfiles - 1 ? idx + 1 : 0;
    /* R_END: terminou naturalmente */
    if (repeat == REP_ONE) return idx;
    if (shuffle && nfiles > 1) {
        int n;
        do { n = sceKernelGetSystemTimeLow() % nfiles; } while (n == idx);
        return n;
    }
    if (idx < nfiles - 1) return idx + 1;
    return repeat == REP_ALL ? 0 : -1;
}

/* ---------- telas ---------- */
static void screen_music(void) {
    int sel = 0;
    pspDebugScreenClear();
    while (running) {
        unsigned int p = pressed();
        if (p & PSP_CTRL_CIRCLE) break;
        if (p & PSP_CTRL_UP && sel > 0) sel--;
        if (p & PSP_CTRL_DOWN && sel < nfiles - 1) sel++;
        if (p & PSP_CTRL_CROSS && nfiles > 0) {
            int idx = sel;
            while (idx >= 0 && running) {
                int r = play(idx);
                idx = next_track(idx, r);
            }
            sel = sel < nfiles ? sel : 0;
            pspDebugScreenClear();
        }

        title("MUSICAS");
        if (nfiles == 0) {
            pr("   Nenhum .mp3 encontrado em %s\n", MUSIC_DIR);
        } else {
            int start = sel > 14 ? sel - 14 : 0;
            for (int i = start; i < nfiles && i < start + 25; i++) {
                pspDebugScreenSetTextColor(i == sel ? C_SEL : C_TEXT);
                pr("   %s %-62.62s\n", i == sel ? ">" : " ", base(i));
            }
            pspDebugScreenSetTextColor(C_TEXT);
            pr("%-70s\n", "");
        }
        footer("Cima/Baixo: mover   X: tocar   O: voltar");
        sceDisplayWaitVblankStart();
    }
    pspDebugScreenClear();
}

static void screen_settings(void) {
    int sel = 0;
    pspDebugScreenClear();
    while (running) {
        unsigned int p = pressed();
        if (p & PSP_CTRL_CIRCLE) break;
        if (p & PSP_CTRL_UP && sel > 0) sel--;
        if (p & PSP_CTRL_DOWN && sel < 3) sel++;
        int dir = (p & PSP_CTRL_RIGHT) || (p & PSP_CTRL_CROSS) ? 1 : (p & PSP_CTRL_LEFT) ? -1 : 0;
        if (dir) {
            if (sel == 0) repeat = (repeat + 3 + dir) % 3;
            else if (sel == 1) shuffle = !shuffle;
            else if (sel == 2 && (p & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) {
                volume += dir * 0x1000;
                if (volume > 0x8000) volume = 0x8000;
                if (volume < 0) volume = 0;
            }
            else if (sel == 3 && (p & PSP_CTRL_CROSS)) break;
        }

        title("CONFIGURACOES");
        char buf[32];
        item(sel == 0, "Repetir:    < %s >",
             repeat == REP_OFF ? "Desligado" : repeat == REP_ALL ? "Todas    " : "Uma      ");
        item(sel == 1, "Aleatorio:  < %s >", shuffle ? "Sim" : "Nao");
        snprintf(buf, sizeof(buf), "%3d%%", volume * 100 / 0x8000);
        item(sel == 2, "Volume:     < %s >", buf);
        item(sel == 3, "%s", "Voltar");
        footer("Cima/Baixo: mover   Esq/Dir: alterar   O: voltar");
        sceDisplayWaitVblankStart();
    }
    pspDebugScreenClear();
}

static void screen_video(void) {
    pspDebugScreenClear();
    while (running) {
        if (pressed() & (PSP_CTRL_CIRCLE | PSP_CTRL_CROSS)) break;
        title("VIDEOS");
        pr("   Player de video ainda nao implementado.\n\n");
        pr("   (Exige decodificar arquivos .pmf via sceMpeg.)\n");
        footer("O: voltar");
        sceDisplayWaitVblankStart();
    }
    pspDebugScreenClear();
}

static void screen_about(void) {
    pspDebugScreenClear();
    while (running) {
        if (pressed() & (PSP_CTRL_CIRCLE | PSP_CTRL_CROSS)) break;
        title("SOBRE");
        pr("   PSP Player v1.0\n\n");
        pr("   Musicas: coloque arquivos .mp3 em %s\n", MUSIC_DIR);
        pr("   Funciona no PPSSPP e em PSP real.\n");
        footer("O: voltar");
        sceDisplayWaitVblankStart();
    }
    pspDebugScreenClear();
}

int main(void) {
    setup_callbacks();
    pspDebugScreenInit();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    sceMp3InitResource();
    scan_files();

    const char *labels[] = { "Musicas", "Videos", "Configuracoes", "Sobre", "Sair" };
    const int N = 5;
    int sel = 0;

    while (running) {
        unsigned int p = pressed();
        if (p & PSP_CTRL_UP) sel = (sel + N - 1) % N;
        if (p & PSP_CTRL_DOWN) sel = (sel + 1) % N;
        if (p & PSP_CTRL_CROSS) {
            if (sel == 0) screen_music();
            else if (sel == 1) screen_video();
            else if (sel == 2) screen_settings();
            else if (sel == 3) screen_about();
            else break;
            oldpad = ~0u; /* evita clique duplo ao voltar */
            continue;
        }

        title("PSP PLAYER");
        for (int i = 0; i < N; i++) item(i == sel, "%s", labels[i]);
        footer("Cima/Baixo: mover   X: selecionar");
        sceDisplayWaitVblankStart();
    }

    sceMp3TermResource();
    sceKernelExitGame();
    return 0;
}
