// The Android app's side of the port: its pause menu (Menu.java) and what the menu changes in the running game.
#include "rt.h"
#include "video.h"
#include "snap.h"
#include "slow.h"
#include "part.h"
#include "../spots.h"
#include <SDL3/SDL.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <cstdlib>
#include <string>
void gyro_turned(float left, float up);                 // gyro.cpp

namespace {
JNIEnv* env() { return static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv()); }

std::string text(JNIEnv* e, jstring s) {
    if (!s) return {};
    const char* c = e->GetStringUTFChars(s, nullptr);
    std::string r = c ? c : "";
    if (c) e->ReleaseStringUTFChars(s, c);
    return r;
}

// One of the activity's methods, from any thread.
struct Call {
    JNIEnv* e = env();
    jobject activity = e ? static_cast<jobject>(SDL_GetAndroidActivity()) : nullptr;
    jclass c = activity ? e->GetObjectClass(activity) : nullptr;
    jmethodID method(const char* name, const char* kind) {
        if (!c) return nullptr;
        jmethodID m = e->GetMethodID(c, name, kind);
        caught();
        return m;
    }
    void caught() { if (e->ExceptionCheck()) { e->ExceptionDescribe(); e->ExceptionClear(); } }
    ~Call() {
        if (c) { caught(); e->DeleteLocalRef(c); }
        if (activity) e->DeleteLocalRef(activity);
    }
};

// Shows the menu and waits for its end. True: quit.
bool menu() {
    Call k;
    jmethodID m = k.method("menu", "()Z");
    return m && k.e->CallBooleanMethod(k.activity, m);
}
void pressed(const std::string& name) {
    Call k;
    jmethodID m = k.method("pressed", "(Ljava/lang/String;)V");
    if (!m) return;
    jstring s = k.e->NewStringUTF(name.c_str());
    k.e->CallVoidMethod(k.activity, m, s);
    k.caught();
    k.e->DeleteLocalRef(s);
}
bool picture(const std::string& path, int w, int h, const uint8_t* rgba) {
    Call k;
    if (!k.c) return false;
    jmethodID m = k.e->GetStaticMethodID(k.c, "picture", "(Ljava/lang/String;IILjava/nio/ByteBuffer;)Z");
    if (!m) return false;
    jstring s = k.e->NewStringUTF(path.c_str());
    jobject b = k.e->NewDirectByteBuffer(const_cast<uint8_t*>(rgba), (jlong)w * h * 4);
    const bool ok = k.e->CallStaticBooleanMethod(k.c, m, s, w, h, b);
    k.caught();
    k.e->DeleteLocalRef(b);
    k.e->DeleteLocalRef(s);
    return ok;
}
void pictures_done(const std::string& dir, int n) {
    Call k;
    jmethodID m = k.method("picturesDone", "(Ljava/lang/String;I)V");
    if (!m) return;
    jstring s = k.e->NewStringUTF(dir.c_str());
    k.e->CallVoidMethod(k.activity, m, s, n);
    k.caught();
    k.e->DeleteLocalRef(s);
}
void snap_told(const std::string& kind, const std::string& path, bool ok, const std::string& why) {
    Call k;
    jmethodID m = k.method("snapTold", "(Ljava/lang/String;Ljava/lang/String;ZLjava/lang/String;)V");
    if (!m) return;
    jstring a = k.e->NewStringUTF(kind.c_str()), b = k.e->NewStringUTF(path.c_str()), w = k.e->NewStringUTF(why.c_str());
    k.e->CallVoidMethod(k.activity, m, a, b, (jboolean)ok, w);
    k.caught();
    for (jstring s : {a, b, w}) k.e->DeleteLocalRef(s);
}
void fell(const std::string& why) {
    Call k;
    jmethodID m = k.method("noVulkan", "(Ljava/lang/String;)V");
    if (!m) return;
    jstring s = k.e->NewStringUTF(why.c_str());
    k.e->CallVoidMethod(k.activity, m, s);
    k.caught();
    k.e->DeleteLocalRef(s);
}
void driver_off(const std::string& why) {
    Call k;
    jmethodID m = k.method("driverOff", "(Ljava/lang/String;)V");
    if (!m) return;
    jstring s = k.e->NewStringUTF(why.c_str());
    k.e->CallVoidMethod(k.activity, m, s);
    k.caught();
    k.e->DeleteLocalRef(s);
}
std::string slow_begin(const std::string& why) {
    Call k;
    jmethodID m = k.method("slowBegin", "(Ljava/lang/String;)Ljava/lang/String;");
    if (!m) return {};
    jstring s = k.e->NewStringUTF(why.c_str());
    auto r = static_cast<jstring>(k.e->CallObjectMethod(k.activity, m, s));
    k.caught();
    const std::string dir = text(k.e, r);
    if (r) k.e->DeleteLocalRef(r);
    k.e->DeleteLocalRef(s);
    return dir;
}
void slow_end(const std::string& dir, const std::string& facts) {
    Call k;
    jmethodID m = k.method("slowEnd", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!m) return;
    jstring a = k.e->NewStringUTF(dir.c_str()), b = k.e->NewStringUTF(facts.c_str());
    k.e->CallVoidMethod(k.activity, m, a, b);
    k.caught();
    for (jstring s : {a, b}) k.e->DeleteLocalRef(s);
}
void slow_bad() {
    Call k;
    if (jmethodID m = k.method("slowBad", "()V")) k.e->CallVoidMethod(k.activity, m);
}
void spot_count() {
    Call k;
    if (jmethodID m = k.method("spotCount", "()V")) k.e->CallVoidMethod(k.activity, m);
}
void spot_ended(const std::string& dir, const std::string& facts) {
    Call k;
    jmethodID m = k.method("spotEnded", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!m) return;
    jstring a = k.e->NewStringUTF(dir.c_str()), b = k.e->NewStringUTF(facts.c_str());
    k.e->CallVoidMethod(k.activity, m, a, b);
    k.caught();
    for (jstring s : {a, b}) k.e->DeleteLocalRef(s);
}
RtGameLayer layer("The Last Story's app", [] {
    spots_set_port({spot_count, spot_ended});
    slow_set_port({slow_begin, slow_end, slow_bad});
    video_set_menu(menu);
    video_set_actions(pressed);
    video_set_report(picture, pictures_done);
    snap_set_told(snap_told);
    video_set_fell(fell);
    video_set_driver_off(driver_off);
    if (const char* b = std::getenv("LASTSTORY_BUTTONS")) video_option("buttons", b);
});
}  // namespace
extern "C" {
JNIEXPORT jstring JNICALL Java_org_laststory_port_GameActivity_part(JNIEnv* e, jclass, jstring file) {
#ifdef WIIKIT_SPLIT
    return e->NewStringUTF(part_load(text(e, file)).c_str());
#else
    return e->NewStringUTF("");                      // the game is in this library
#endif
}
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_option(JNIEnv* e, jclass, jstring name, jstring value) {
    video_option(text(e, name), text(e, value));
}
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_below(JNIEnv* e, jclass, jobject s, jint w, jint h) {
    video_below_window(s ? ANativeWindow_fromSurface(e, s) : nullptr, w, h);      // (with a reference of its own, the renderer gives it back)
}
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_touch(JNIEnv*, jclass, jboolean on, jint buttons, jfloat lx, jfloat ly, jfloat rx, jfloat ry) { video_touch(on, (uint32_t)buttons, lx, ly, rx, ry); }
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_turned(JNIEnv*, jclass, jfloat left, jfloat up) { gyro_turned(left, up); }     // (gyro.cpp)
JNIEXPORT jint JNICALL Java_org_laststory_port_GameActivity_prompts(JNIEnv*, jclass) { return (jint)video_prompts(); }
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_slowNote(JNIEnv* e, jclass, jstring line) { slow_note(text(e, line)); }
JNIEXPORT jstring JNICALL Java_org_laststory_port_GameActivity_place(JNIEnv* e, jclass) { return e->NewStringUTF(video_place().c_str()); }
JNIEXPORT jstring JNICALL Java_org_laststory_port_GameActivity_renderer(JNIEnv* e, jclass) { return e->NewStringUTF(video_renderer()); }
JNIEXPORT jstring JNICALL Java_org_laststory_port_GameActivity_stats(JNIEnv* e, jclass) { return e->NewStringUTF(video_stats().c_str()); }
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_onePicture(JNIEnv* e, jclass, jstring dir) { video_picture(text(e, dir)); }
JNIEXPORT jboolean JNICALL Java_org_laststory_port_GameActivity_snapSave(JNIEnv* e, jclass, jstring path, jstring info) { return snap_save(text(e, path), text(e, info)); }
JNIEXPORT jboolean JNICALL Java_org_laststory_port_GameActivity_snapLoad(JNIEnv* e, jclass, jstring path, jstring before, jstring info) {
    return snap_load(text(e, path), text(e, before), text(e, info));
}
JNIEXPORT jboolean JNICALL Java_org_laststory_port_GameActivity_spotStart(JNIEnv* e, jclass, jstring state, jstring own, jstring nand, jstring dir, jstring info, jint play, jint heavy) {
    SpotAsk a;
    a.state = text(e, state); a.own = text(e, own); a.nand = text(e, nand); a.dir = text(e, dir); a.info = text(e, info);
    a.play = play; a.heavy = heavy;
    return spots_start(a);
}
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_spotFailed(JNIEnv*, jclass) { spots_failed(); }
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_spotGo(JNIEnv*, jclass) { spots_go(); }
JNIEXPORT void JNICALL Java_org_laststory_port_GameActivity_spotStop(JNIEnv*, jclass) { spots_stop(); }
JNIEXPORT jboolean JNICALL Java_org_laststory_port_GameActivity_spotBack(JNIEnv* e, jclass, jstring own, jstring nand) { return spots_back(text(e, own), text(e, nand)); }
JNIEXPORT jstring JNICALL Java_org_laststory_port_GameActivity_snapInfo(JNIEnv* e, jclass, jstring path) { return e->NewStringUTF(snap_info(text(e, path)).c_str()); }
JNIEXPORT jboolean JNICALL Java_org_laststory_port_GameActivity_pictures(JNIEnv* e, jclass, jstring dir) { return video_report(text(e, dir)); }
}
