/* What the shared port launcher (android/launcher) hears from native code. The game ends its process
 * itself (ExitProcess and the CRT's exit end in main.c's void_process_exit, then _exit), so Java cannot
 * see that exit after the fact: GameActivity.onGameExit(code) runs right before it and records the exit
 * with the launcher (Launch.exiting), which opens again after a clean one. The activity also asks why
 * the PE images of the game could not be made (pe_images.c) to show the player the file at fault. */
#ifdef CRASHDAY_ANDROID_APP
#include <jni.h>
#include <stdint.h>

void void_log(const char *fmt, ...);
const char *void_pe_problem(void);   /* pe_images.c */

static JavaVM *exit_vm;
static jclass exit_class;

/* GameActivity.nativeExitCallback(): the class whose static onGameExit(int) hears the game's own exit. */
JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeExitCallback(JNIEnv *env, jclass type)
{
    if (__atomic_load_n(&exit_class, __ATOMIC_ACQUIRE)) return;
    JavaVM *vm = NULL;
    if ((*env)->GetJavaVM(env, &vm) != JNI_OK || !vm) return;
    jclass global = (jclass)(*env)->NewGlobalRef(env, type);
    if (!global) return;
    exit_vm = vm;
    __atomic_store_n(&exit_class, global, __ATOMIC_RELEASE);
}

/* main.c's void_process_exit, right before _exit, on whichever guest thread ends the game. That thread is
 * left attached: the process ends next. */
void void_android_process_exit(uint32_t code)
{
    jclass type = __atomic_load_n(&exit_class, __ATOMIC_ACQUIRE);
    if (!type || !exit_vm) return;
    JNIEnv *env = NULL;
    jint state = (*exit_vm)->GetEnv(exit_vm, (void **)&env, JNI_VERSION_1_6);
    if (state == JNI_EDETACHED && (*exit_vm)->AttachCurrentThread(exit_vm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID method = (*env)->GetStaticMethodID(env, type, "onGameExit", "(I)V");
    if (method) (*env)->CallStaticVoidMethod(env, type, method, (jint)code);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[port] launcher exit callback failed");
    }
}

/* GameActivity.nativeImageProblem(): "missing" or "mismatch", a tab and the file below the game folder
 * (Bin/Engine.dll) when the images could not be made; null otherwise. */
JNIEXPORT jstring JNICALL Java_org_painkiller_port_GameActivity_nativeImageProblem(JNIEnv *env, jclass type)
{
    (void)type;
    const char *problem = void_pe_problem();
    return problem && *problem ? (*env)->NewStringUTF(env, problem) : NULL;
}

/* The selected renderer could not start or lost its GPU device (render/pkr_present.c pkr_renderer_failed,
 * after the native record; `recorded`: it was written): GameActivity.onRendererFailed opens the launcher,
 * which offers its next renderer, and ends the process. Returns only when Java cannot be reached (the
 * caller then exits; the launcher shows the offer when it is opened next). */
void void_android_renderer_failed(const char *reason, int device_lost, int recorded)
{
    jclass type = __atomic_load_n(&exit_class, __ATOMIC_ACQUIRE);
    if (!type || !exit_vm) return;
    JNIEnv *env = NULL;
    jint state = (*exit_vm)->GetEnv(exit_vm, (void **)&env, JNI_VERSION_1_6);
    if (state == JNI_EDETACHED && (*exit_vm)->AttachCurrentThread(exit_vm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    /* the reasons are ASCII; NewStringUTF wants modified UTF-8 */
    char text[512];
    size_t n = 0;
    for (; reason && reason[n] && n + 1 < sizeof text; ++n) text[n] = (unsigned char)reason[n] < 0x80 ? reason[n] : '?';
    text[n] = 0;
    jmethodID method = (*env)->GetStaticMethodID(env, type, "onRendererFailed", "(Ljava/lang/String;ZZ)V");
    jstring message = (*env)->NewStringUTF(env, text);
    if (method && message) (*env)->CallStaticVoidMethod(env, type, method, message, device_lost ? JNI_TRUE : JNI_FALSE,
        recorded ? JNI_TRUE : JNI_FALSE);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[port] launcher renderer failure callback failed");
    }
}
#endif
