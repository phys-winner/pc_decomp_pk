/* JNI of org.painkiller.port.TextureCache over pktexconv.h. */
#include <jni.h>
#include <string>

#include "pktexconv.h"

namespace {

std::string text(JNIEnv *env, jstring value)
{
    if (!value) return std::string();
    const char *chars = env->GetStringUTFChars(value, nullptr);
    std::string out = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(value, chars);
    return out;
}

}  // namespace

extern "C" JNIEXPORT jlongArray JNICALL Java_org_painkiller_port_TextureCache_nativeScan(
    JNIEnv *env, jclass, jstring game, jstring cache, jstring index, jint archive_fd)
{
    std::string g = text(env, game), c = text(env, cache), i = text(env, index);
    pktex_status s;
    if (pktex_scan(g.c_str(), c.empty() ? nullptr : c.c_str(), i.c_str(), archive_fd, &s)) return nullptr;
    jlong values[11] = { s.textures, s.bytes, s.converted_format, s.converted_textures, s.converted_bytes,
                         static_cast<jlong>(s.source_formats), s.stale, s.archives, s.unreadable, s.other,
                         static_cast<jlong>(s.converted_formats) };
    jlongArray out = env->NewLongArray(11);
    if (out) env->SetLongArrayRegion(out, 0, 11, values);
    return out;
}

/* sources: bit PKTC_SRC_* of the DXT formats to convert (the launcher's selective conversion), 0 all of them. */
extern "C" JNIEXPORT jint JNICALL Java_org_painkiller_port_TextureCache_nativeConvert(
    JNIEnv *env, jclass, jstring game, jstring cache, jint format, jint threads, jint sources, jstring index, jint archive_fd)
{
    std::string g = text(env, game), c = text(env, cache), i = text(env, index);
    return pktex_convert_sources(g.c_str(), c.c_str(), format, threads, static_cast<uint32_t>(sources), i.c_str(), archive_fd);
}

extern "C" JNIEXPORT jint JNICALL Java_org_painkiller_port_TextureCache_nativeRemove(JNIEnv *env, jclass, jstring cache)
{
    std::string c = text(env, cache);
    return pktex_remove(c.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_org_painkiller_port_TextureCache_nativeCancel(JNIEnv *, jclass)
{
    pktex_cancel();
}

extern "C" JNIEXPORT jlongArray JNICALL Java_org_painkiller_port_TextureCache_nativeProgress(JNIEnv *env, jclass)
{
    pktex_progress p;
    pktex_get_progress(&p);
    jlong values[4] = { p.done, p.total, p.bytes_done, p.bytes_total };
    jlongArray out = env->NewLongArray(4);
    if (out) env->SetLongArrayRegion(out, 0, 4, values);
    return out;
}

extern "C" JNIEXPORT jstring JNICALL Java_org_painkiller_port_TextureCache_nativeMessage(JNIEnv *env, jclass)
{
    pktex_progress p;
    pktex_get_progress(&p);
    return env->NewStringUTF(p.message);
}
