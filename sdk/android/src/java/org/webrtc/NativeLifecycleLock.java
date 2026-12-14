/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

package org.webrtc;

import androidx.annotation.Nullable;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.PriorityBlockingQueue;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.locks.ReentrantReadWriteLock;

/**
 * Thread-safe lifecycle lock for WebRTC native object wrappers. Guards native pointer access with a
 * read-lock and destruction with a write-lock, preventing Use-After-Free race conditions between
 * JNI method calls and dispose().
 *
 * <p>A call that can block on a WebRTC thread must not hold the lock of another object that it
 * passes to the native code, since that object may be disposed on the blocked thread. Use {@link
 * #callWithRef} and its variants for such arguments, which hold a native reference instead.
 *
 * <p>Once a dispose has started, new calls behave as if the object had been disposed instead of
 * waiting for it, since the dispose waits for calls in progress.
 *
 * <p>For the same reason, a dispose must not wait on a WebRTC thread. Wrappers of objects that can
 * be disposed on such a thread use {@link #dispose(NativeDisposer, boolean)} or {@link
 * #disposeOnTeardownThread}.
 */
class NativeLifecycleLock {
  public interface NativeCallable<T> {
    T call();
  }

  public interface NativePointerCallable<T> {
    T call(long nativePointer);
  }

  public interface NativeRunnable {
    void run();
  }

  public interface NativePointerRunnable {
    void run(long nativePointer);
  }

  public interface NativeDisposer {
    void dispose(long nativePointer);
  }

  // Runs disposeOnTeardownThread() and deferred dispose(NativeDisposer, boolean) requests on a
  // thread that exits when idle. Requests run in order, except that disposeOnTeardownThreadLast()
  // requests run after all other queued requests.
  private static final ThreadPoolExecutor teardownExecutor = createTeardownExecutor();

  private final ReentrantReadWriteLock lock = new ReentrantReadWriteLock();
  private final String className;
  private long nativePointer;
  // Set once the disposer has returned. disposeOnTeardownThread() clears nativePointer before it
  // runs the disposer.
  private volatile boolean disposeCompleted;
  // Set when a dispose starts, before it waits for calls in progress.
  private volatile boolean disposing;

  NativeLifecycleLock(String className, long nativePointer) {
    this.className = className;
    this.nativePointer = nativePointer;
    this.disposeCompleted = nativePointer == 0;
  }

  <T> T call(NativeCallable<T> callable) {
    if (!lockForCall()) {
      throw disposedException();
    }
    try {
      return callable.call();
    } finally {
      lock.readLock().unlock();
    }
  }

  <T> T call(NativePointerCallable<T> callable) {
    if (!lockForCall()) {
      throw disposedException();
    }
    try {
      return callable.call(nativePointer);
    } finally {
      lock.readLock().unlock();
    }
  }

  @Nullable
  <T> T callOrDefault(NativeCallable<T> callable, @Nullable T defaultValue) {
    if (!lockForCall()) {
      Logging.w(className, className + " has been disposed.");
      return defaultValue;
    }
    try {
      return callable.call();
    } finally {
      lock.readLock().unlock();
    }
  }

  @Nullable
  <T> T callOrDefault(NativePointerCallable<T> callable, @Nullable T defaultValue) {
    if (!lockForCall()) {
      Logging.w(className, className + " has been disposed.");
      return defaultValue;
    }
    try {
      return callable.call(nativePointer);
    } finally {
      lock.readLock().unlock();
    }
  }

  /**
   * Calls {@code callable} with a reference to the native object, which must implement
   * webrtc::RefCountInterface. Unlike {@link #call}, the lock is only held while taking the
   * reference, so dispose() doesn't wait for the call. Use this for objects that are passed as
   * arguments to a call that can block on a WebRTC thread.
   *
   * @throws IllegalStateException if the object has been disposed.
   */
  <T> T callWithRef(NativePointerCallable<T> callable) {
    return callAndRelease(call(NativeLifecycleLock::addRef), callable);
  }

  /**
   * Like {@link #callWithRef}, but returns {@code defaultValue} if the object has been disposed.
   */
  @Nullable
  <T> T callWithRefOrDefault(NativePointerCallable<T> callable, @Nullable T defaultValue) {
    long ptr = callOrDefault(NativeLifecycleLock::addRef, 0L);
    return ptr == 0 ? defaultValue : callAndRelease(ptr, callable);
  }

  /**
   * Like {@link #callWithRef}, but returns false without running {@code runnable} if the object has
   * been disposed.
   */
  boolean runWithRefIfAlive(NativePointerRunnable runnable) {
    long ptr = callOrDefault(NativeLifecycleLock::addRef, 0L);
    if (ptr == 0) {
      return false;
    }
    callAndRelease(
        ptr,
        p -> {
          runnable.run(p);
          return null;
        });
    return true;
  }

  private static long addRef(long ptr) {
    JniCommon.nativeAddRef(ptr);
    return ptr;
  }

  // Releases the reference that addRef() took, after calling `callable`.
  private static <T> T callAndRelease(long ptr, NativePointerCallable<T> callable) {
    try {
      return callable.call(ptr);
    } finally {
      JniCommon.nativeReleaseRef(ptr);
    }
  }

  void run(NativeRunnable runnable) {
    if (!lockForCall()) {
      throw disposedException();
    }
    try {
      runnable.run();
    } finally {
      lock.readLock().unlock();
    }
  }

  void run(NativePointerRunnable runnable) {
    if (!lockForCall()) {
      throw disposedException();
    }
    try {
      runnable.run(nativePointer);
    } finally {
      lock.readLock().unlock();
    }
  }

  boolean runIfAlive(NativeRunnable runnable) {
    if (!lockForCall()) {
      Logging.w(className, className + " has been disposed.");
      return false;
    }
    try {
      runnable.run();
      return true;
    } finally {
      lock.readLock().unlock();
    }
  }

  boolean runIfAlive(NativePointerRunnable runnable) {
    if (!lockForCall()) {
      Logging.w(className, className + " has been disposed.");
      return false;
    }
    try {
      runnable.run(nativePointer);
      return true;
    } finally {
      lock.readLock().unlock();
    }
  }

  boolean isDisposed() {
    if (!lockForCall()) {
      return true;
    }
    lock.readLock().unlock();
    return false;
  }

  void dispose(NativeDisposer disposer) {
    // A dispose() that runs concurrently with another one waits for the write lock below, so that
    // it doesn't return before the native object has been disposed. Holding the write lock means
    // that the disposer called dispose().
    if (disposeCompleted || lock.isWriteLockedByCurrentThread()) {
      return;
    }
    disposing = true;
    lock.writeLock().lock();
    try {
      if (nativePointer != 0) {
        try {
          disposer.dispose(nativePointer);
        } finally {
          nativePointer = 0;
          disposeCompleted = true;
        }
      }
    } finally {
      lock.writeLock().unlock();
    }
  }

  /**
   * Like {@link #dispose(NativeDisposer)}, but queues the disposal on the shared teardown thread
   * and returns right away if {@code onWebRtcThread} is true or the current thread is in a call on
   * this object. A WebRTC thread must not wait for calls in progress, since they may be waiting for
   * that thread, and a call can't wait for itself. New calls fail once this returns.
   */
  void dispose(NativeDisposer disposer, boolean onWebRtcThread) {
    if (!onWebRtcThread && lock.getReadHoldCount() == 0) {
      dispose(disposer);
      return;
    }
    if (disposeCompleted || disposing) {
      return;
    }
    disposing = true;
    queueTeardown(() -> dispose(disposer), /* runLast= */ false);
  }

  /**
   * Disposes the native object on a shared teardown thread, which handles requests in order.
   *
   * <p>On that thread, this waits for in-flight calls to finish, marks this lock as disposed and
   * then calls {@code disposer} without holding the lock. The disposer may therefore block on
   * WebRTC threads and trigger callbacks that call back into the object.
   *
   * @param waitForCompletion Whether to block until the native object has been disposed, including
   *     when an earlier request is still disposing it. Must be false on threads that in-flight
   *     calls or native teardown may block on, such as WebRTC threads, and in disposers. Ignored if
   *     the current thread holds the read lock, since waiting would then deadlock.
   */
  void disposeOnTeardownThread(NativeDisposer disposer, boolean waitForCompletion) {
    disposeOnTeardownThread(disposer, waitForCompletion, /* runLast= */ false);
  }

  /**
   * Like {@link #disposeOnTeardownThread(NativeDisposer, boolean)}, but the request runs after all
   * other queued teardown requests, including ones queued while it waits. Used for the object that
   * owns the WebRTC threads, since the other requests may need those threads.
   */
  void disposeOnTeardownThreadLast(NativeDisposer disposer, boolean waitForCompletion) {
    disposeOnTeardownThread(disposer, waitForCompletion, /* runLast= */ true);
  }

  private void disposeOnTeardownThread(
      NativeDisposer disposer, boolean waitForCompletion, boolean runLast) {
    boolean wait = waitForCompletion && lock.getReadHoldCount() == 0;
    // `disposing` is already set while an earlier request is pending or its disposer runs. A
    // request that waits is then queued anyway; requests run in order, so it completes once the
    // disposer has returned.
    if (disposeCompleted || (!wait && disposing)) {
      return;
    }
    // New calls fail from now on, even while the teardown thread is busy with other requests.
    disposing = true;
    CountDownLatch disposed = new CountDownLatch(1);
    queueTeardown(
        () -> {
          try {
            long ptr = detach();
            if (ptr != 0) {
              disposer.dispose(ptr);
            }
          } finally {
            disposeCompleted = true;
            disposed.countDown();
          }
        },
        runLast);
    if (wait) {
      ThreadUtils.awaitUninterruptibly(disposed);
    }
  }

  long getNativePointer() {
    if (!lockForCall()) {
      throw disposedException();
    }
    try {
      return nativePointer;
    } finally {
      lock.readLock().unlock();
    }
  }

  // Takes the read lock if the object hasn't been disposed and no dispose has started. A call
  // doesn't wait for a pending dispose, which waits for calls in progress that may in turn wait for
  // the calling thread. Calls nested in another call or in dispose() on the same thread still
  // succeed while the object hasn't been disposed.
  private boolean lockForCall() {
    if (disposing && lock.getReadHoldCount() == 0 && !lock.isWriteLockedByCurrentThread()) {
      return false;
    }
    // Unlike lock(), tryLock() doesn't wait for a queued writer. It fails only while a dispose
    // holds the write lock.
    if (!lock.readLock().tryLock()) {
      return false;
    }
    if (nativePointer == 0) {
      lock.readLock().unlock();
      return false;
    }
    return true;
  }

  private IllegalStateException disposedException() {
    return new IllegalStateException(className + " has been disposed.");
  }

  // Waits for in-flight calls to finish, marks this lock as disposed and returns the native
  // pointer, or 0 if already disposed.
  private long detach() {
    lock.writeLock().lock();
    try {
      long ptr = nativePointer;
      nativePointer = 0;
      return ptr;
    } finally {
      lock.writeLock().unlock();
    }
  }

  private static void queueTeardown(Runnable runnable, boolean runLast) {
    teardownExecutor.execute(new TeardownRequest(runnable, runLast));
  }

  // A request for the teardown thread. Requests run in the order they were queued, except that
  // `runLast` requests run after all others.
  private static final class TeardownRequest implements Runnable, Comparable<TeardownRequest> {
    private static final AtomicLong nextSequenceNumber = new AtomicLong();

    private final Runnable runnable;
    private final boolean runLast;
    private final long sequenceNumber = nextSequenceNumber.getAndIncrement();

    TeardownRequest(Runnable runnable, boolean runLast) {
      this.runnable = runnable;
      this.runLast = runLast;
    }

    @Override
    public void run() {
      runnable.run();
    }

    @Override
    public int compareTo(TeardownRequest other) {
      if (runLast != other.runLast) {
        return runLast ? 1 : -1;
      }
      return Long.compare(sequenceNumber, other.sequenceNumber);
    }
  }

  private static ThreadPoolExecutor createTeardownExecutor() {
    ThreadPoolExecutor executor =
        new ThreadPoolExecutor(
            /* corePoolSize= */ 1,
            /* maximumPoolSize= */ 1,
            /* keepAliveTime= */ 10,
            TimeUnit.SECONDS,
            // Only holds TeardownRequests, see queueTeardown().
            new PriorityBlockingQueue<>(),
            runnable -> {
              Thread thread = new Thread(runnable, "WebRtcTeardown");
              thread.setDaemon(true);
              return thread;
            });
    executor.allowCoreThreadTimeOut(true);
    return executor;
  }
}
