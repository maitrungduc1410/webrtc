/*
 *  Copyright 2017 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include <jni.h>

#include "api/ref_count.h"
#include "api/task_queue/task_queue_base.h"
#include "rtc_base/thread.h"
#include "sdk/android/generated_base_jni/JniCommon_jni.h"
#include "sdk/android/src/jni/jni_helpers.h"
#include "third_party/jni_zero/jni_zero.h"

namespace webrtc {
namespace jni {

static void JNI_JniCommon_AddRef(JNIEnv* jni,
                                 jlong j_native_ref_counted_pointer) {
  reinterpret_cast<RefCountInterface*>(j_native_ref_counted_pointer)->AddRef();
}

static void JNI_JniCommon_ReleaseRef(JNIEnv* jni,
                                     jlong j_native_ref_counted_pointer) {
  reinterpret_cast<RefCountInterface*>(j_native_ref_counted_pointer)->Release();
}

static jni_zero::ScopedJavaLocalRef<jobject> JNI_JniCommon_AllocateByteBuffer(
    JNIEnv* jni,
    jint size) {
  void* new_data = ::operator new(size);
  return NewDirectByteBuffer(jni, new_data, size);
}

static void JNI_JniCommon_FreeByteBuffer(
    JNIEnv* jni,
    const jni_zero::JavaRef<jobject>& byte_buffer) {
  void* data = jni->GetDirectBufferAddress(byte_buffer.obj());
  ::operator delete(data);
}

// Returns true if the current thread is a WebRTC thread or task queue. Native
// PeerConnection and factory teardown may need to run tasks on those, so
// callers on them must not wait for it. Application threads that are wrapped
// as a webrtc::Thread, such as the thread that created a PeerConnectionFactory,
// are not WebRTC threads. Java dispose() would therefore deadlock on a wrapped
// thread that native code uses as a WebRTC thread, such as a signaling thread.
static jboolean JNI_JniCommon_IsOnWebRtcThread(JNIEnv* jni) {
  TaskQueueBase* current = TaskQueueBase::Current();
  if (current == nullptr) {
    return false;
  }
  // CreatePeerConnectionFactoryForJava() wraps the calling application thread
  // as a webrtc::Thread that isn't owned by WebRTC, which also makes it the
  // current task queue.
  Thread* thread = Thread::Current();
  return thread != current || thread->IsOwned();
}

}  // namespace jni
}  // namespace webrtc

DEFINE_JNI(JniCommon)
