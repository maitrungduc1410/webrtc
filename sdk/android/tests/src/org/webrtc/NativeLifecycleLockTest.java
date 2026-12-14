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

import static com.google.common.truth.Truth.assertThat;
import static org.junit.Assert.fail;

import androidx.test.runner.AndroidJUnit4;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.annotation.Config;

@RunWith(AndroidJUnit4.class)
@Config(manifest = Config.NONE)
public class NativeLifecycleLockTest {
  private static final long FAKE_PTR = 0x12345678L;
  private NativeLifecycleLock lifecycleLock;
  private final FakeJniCommonNatives jniCommonNatives = new FakeJniCommonNatives();

  /** Counts the references that NativeLifecycleLock takes on FAKE_PTR. */
  private static class FakeJniCommonNatives implements JniCommon.Natives {
    final AtomicInteger refCount = new AtomicInteger(0);

    @Override
    public void addRef(long refCountedPointer) {
      assertThat(refCountedPointer).isEqualTo(FAKE_PTR);
      refCount.incrementAndGet();
    }

    @Override
    public void releaseRef(long refCountedPointer) {
      assertThat(refCountedPointer).isEqualTo(FAKE_PTR);
      refCount.decrementAndGet();
    }

    @Override
    public ByteBuffer allocateByteBuffer(int size) {
      throw new UnsupportedOperationException();
    }

    @Override
    public void freeByteBuffer(ByteBuffer buffer) {
      throw new UnsupportedOperationException();
    }

    @Override
    public boolean isOnWebRtcThread() {
      return false;
    }
  }

  @Before
  public void setUp() {
    JniCommonJni.setInstanceForTesting(jniCommonNatives);
    lifecycleLock = new NativeLifecycleLock("TestClass", FAKE_PTR);
  }

  @After
  public void tearDown() {
    JniCommonJni.setInstanceForTesting(null);
  }

  @Test
  public void testCallWithPointerReturnsValue() {
    String result =
        lifecycleLock.call(
            ptr -> {
              assertThat(ptr).isEqualTo(FAKE_PTR);
              return "success";
            });
    assertThat(result).isEqualTo("success");
  }

  @Test
  public void testCallNoArgReturnsValue() {
    String result = lifecycleLock.call(() -> "success");
    assertThat(result).isEqualTo("success");
  }

  @Test
  public void testCallOrDefaultReturnsValueWhenAlive() {
    assertThat(lifecycleLock.callOrDefault(() -> "alive", "default")).isEqualTo("alive");
    assertThat(lifecycleLock.callOrDefault(ptr -> "ptr:" + ptr, "default"))
        .isEqualTo("ptr:" + FAKE_PTR);
  }

  @Test
  public void testCallOrDefaultReturnsDefaultAfterDispose() {
    lifecycleLock.dispose(ptr -> {});
    assertThat(lifecycleLock.callOrDefault(() -> "alive", "default")).isEqualTo("default");
    assertThat(lifecycleLock.callOrDefault(ptr -> "alive", "default")).isEqualTo("default");
  }

  @Test
  public void testCallWithRefOrDefaultHoldsReferenceDuringCall() {
    String result =
        lifecycleLock.callWithRefOrDefault(
            ptr -> {
              assertThat(ptr).isEqualTo(FAKE_PTR);
              assertThat(jniCommonNatives.refCount.get()).isEqualTo(1);
              return "success";
            },
            "default");
    assertThat(result).isEqualTo("success");
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testCallWithRefOrDefaultReleasesReferenceOnException() {
    try {
      lifecycleLock.callWithRefOrDefault(
          ptr -> {
            throw new IllegalArgumentException();
          },
          "default");
      fail("Expected IllegalArgumentException");
    } catch (IllegalArgumentException e) {
      // Expected.
    }
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testCallWithRefOrDefaultReturnsDefaultAfterDispose() {
    lifecycleLock.dispose(ptr -> {});
    assertThat(lifecycleLock.callWithRefOrDefault(ptr -> "alive", "default")).isEqualTo("default");
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testDisposeDoesNotWaitForCallWithRef() throws Exception {
    CountDownLatch callStarted = new CountDownLatch(1);
    CountDownLatch allowCallToComplete = new CountDownLatch(1);
    Thread caller =
        new Thread(
            () ->
                lifecycleLock.callWithRefOrDefault(
                    ptr -> {
                      callStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowCallToComplete);
                      return null;
                    },
                    null));
    caller.start();
    try {
      assertThat(callStarted.await(5, TimeUnit.SECONDS)).isTrue();
      lifecycleLock.dispose(ptr -> {});
      assertThat(lifecycleLock.isDisposed()).isTrue();
      // The call still holds its reference.
      assertThat(jniCommonNatives.refCount.get()).isEqualTo(1);
    } finally {
      allowCallToComplete.countDown();
    }
    caller.join(5000);
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testCallWithRefHoldsReferenceDuringCall() {
    String result =
        lifecycleLock.callWithRef(
            ptr -> {
              assertThat(ptr).isEqualTo(FAKE_PTR);
              assertThat(jniCommonNatives.refCount.get()).isEqualTo(1);
              return "success";
            });
    assertThat(result).isEqualTo("success");
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testCallWithRefAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    try {
      lifecycleLock.callWithRef(ptr -> "failed");
      fail("Expected IllegalStateException");
    } catch (IllegalStateException e) {
      // Expected.
    }
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testRunWithRefIfAliveHoldsReferenceDuringCall() {
    AtomicLong seenPtr = new AtomicLong(0);
    AtomicInteger refCountDuringCall = new AtomicInteger(0);
    assertThat(
            lifecycleLock.runWithRefIfAlive(
                ptr -> {
                  seenPtr.set(ptr);
                  refCountDuringCall.set(jniCommonNatives.refCount.get());
                }))
        .isTrue();
    assertThat(seenPtr.get()).isEqualTo(FAKE_PTR);
    assertThat(refCountDuringCall.get()).isEqualTo(1);
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testRunWithRefIfAliveReturnsFalseAfterDispose() {
    lifecycleLock.dispose(ptr -> {});
    AtomicBoolean executed = new AtomicBoolean(false);
    assertThat(lifecycleLock.runWithRefIfAlive(ptr -> executed.set(true))).isFalse();
    assertThat(executed.get()).isFalse();
    assertThat(jniCommonNatives.refCount.get()).isEqualTo(0);
  }

  @Test
  public void testRunWithPointerExecutes() {
    AtomicLong seenPtr = new AtomicLong(0);
    lifecycleLock.run(seenPtr::set);
    assertThat(seenPtr.get()).isEqualTo(FAKE_PTR);
  }

  @Test
  public void testRunNoArgExecutes() {
    AtomicBoolean executed = new AtomicBoolean(false);
    lifecycleLock.run(() -> executed.set(true));
    assertThat(executed.get()).isTrue();
  }

  @Test
  public void testRunIfAliveExecutesWhenAlive() {
    AtomicBoolean noArgExecuted = new AtomicBoolean(false);
    AtomicLong seenPtr = new AtomicLong(0);

    assertThat(lifecycleLock.runIfAlive(() -> noArgExecuted.set(true))).isTrue();
    assertThat(lifecycleLock.runIfAlive(seenPtr::set)).isTrue();
    assertThat(noArgExecuted.get()).isTrue();
    assertThat(seenPtr.get()).isEqualTo(FAKE_PTR);
  }

  @Test
  public void testRunIfAliveReturnsFalseAfterDispose() {
    lifecycleLock.dispose(ptr -> {});
    AtomicBoolean executed = new AtomicBoolean(false);

    assertThat(lifecycleLock.runIfAlive(() -> executed.set(true))).isFalse();
    assertThat(lifecycleLock.runIfAlive(ptr -> executed.set(true))).isFalse();
    assertThat(executed.get()).isFalse();
  }

  @Test
  public void testGetNativePointer() {
    assertThat(lifecycleLock.getNativePointer()).isEqualTo(FAKE_PTR);
  }

  @Test
  public void testIsDisposedInitiallyFalse() {
    assertThat(lifecycleLock.isDisposed()).isFalse();
  }

  @Test
  public void testDisposeExecutesDisposerAndSetsDisposed() {
    AtomicLong disposedPtr = new AtomicLong(0);
    lifecycleLock.dispose(disposedPtr::set);

    assertThat(disposedPtr.get()).isEqualTo(FAKE_PTR);
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposeIsIdempotent() {
    AtomicInteger callCount = new AtomicInteger(0);
    lifecycleLock.dispose(ptr -> callCount.incrementAndGet());
    lifecycleLock.dispose(ptr -> callCount.incrementAndGet());

    assertThat(callCount.get()).isEqualTo(1);
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test(expected = IllegalStateException.class)
  public void testCallWithPointerAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    lifecycleLock.call(ptr -> "failed");
  }

  @Test(expected = IllegalStateException.class)
  public void testCallNoArgAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    lifecycleLock.call(() -> "failed");
  }

  @Test(expected = IllegalStateException.class)
  public void testRunWithPointerAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    lifecycleLock.run(ptr -> {});
  }

  @Test(expected = IllegalStateException.class)
  public void testRunNoArgAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    lifecycleLock.run(() -> {});
  }

  @Test(expected = IllegalStateException.class)
  public void testGetNativePointerAfterDisposeThrowsIllegalStateException() {
    lifecycleLock.dispose(ptr -> {});
    lifecycleLock.getNativePointer();
  }

  @Test
  public void testExceptionMessageContainsClassName() {
    lifecycleLock.dispose(ptr -> {});
    try {
      lifecycleLock.call(ptr -> "failed");
      fail("Expected IllegalStateException");
    } catch (IllegalStateException e) {
      assertThat(e).hasMessageThat().contains("TestClass has been disposed.");
    }
  }

  @Test
  public void testDisposeBlocksUntilInFlightCallFinishes() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    CountDownLatch disposeFinished = new CountDownLatch(1);
    AtomicBoolean callCompleted = new AtomicBoolean(false);

    Thread threadA =
        new Thread(
            () -> {
              lifecycleLock.run(
                  () -> {
                    inFlightStarted.countDown();
                    try {
                      allowInFlightToComplete.await(5, TimeUnit.SECONDS);
                      callCompleted.set(true);
                    } catch (InterruptedException e) {
                      Thread.currentThread().interrupt();
                    }
                  });
            });
    threadA.start();

    assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();

    Thread threadB =
        new Thread(
            () -> {
              lifecycleLock.dispose(ptr -> {});
              disposeFinished.countDown();
            });
    threadB.start();

    // Verify dispose does not finish while in-flight read lock is held.
    assertThat(disposeFinished.await(100, TimeUnit.MILLISECONDS)).isFalse();
    assertThat(callCompleted.get()).isFalse();

    allowInFlightToComplete.countDown();
    threadA.join(5000);
    threadB.join(5000);

    assertThat(callCompleted.get()).isTrue();
    assertThat(disposeFinished.getCount()).isEqualTo(0);
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testCallDuringPendingDisposeDoesNotWait() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    Thread disposer = new Thread(() -> lifecycleLock.dispose(ptr -> {}));
    try {
      reader.start();
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      disposer.start();
      waitUntilDisposeStarted(disposer);

      // A new call on another thread neither runs nor waits for the dispose.
      AtomicReference<String> result = new AtomicReference<>();
      Thread caller =
          new Thread(() -> result.set(lifecycleLock.callOrDefault(() -> "alive", "disposed")));
      caller.start();
      caller.join(5000);
      assertThat(caller.isAlive()).isFalse();
      assertThat(result.get()).isEqualTo("disposed");
    } finally {
      allowInFlightToComplete.countDown();
    }
    reader.join(5000);
    disposer.join(5000);
    assertThat(reader.isAlive()).isFalse();
    assertThat(disposer.isAlive()).isFalse();
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testThrowingCallsDuringPendingDisposeDoNotWait() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    Thread disposer = new Thread(() -> lifecycleLock.dispose(ptr -> {}));
    try {
      reader.start();
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      disposer.start();
      waitUntilDisposeStarted(disposer);

      // Calls on another thread throw instead of waiting for the dispose.
      AtomicInteger thrown = new AtomicInteger(0);
      List<Runnable> calls = new ArrayList<>();
      calls.add(() -> lifecycleLock.call(() -> "alive"));
      calls.add(() -> lifecycleLock.call(ptr -> "alive"));
      calls.add(() -> lifecycleLock.run(() -> {}));
      calls.add(() -> lifecycleLock.run(ptr -> {}));
      calls.add(() -> lifecycleLock.getNativePointer());
      Thread caller =
          new Thread(
              () -> {
                for (Runnable call : calls) {
                  try {
                    call.run();
                  } catch (IllegalStateException e) {
                    thrown.incrementAndGet();
                  }
                }
              });
      caller.start();
      caller.join(5000);
      assertThat(caller.isAlive()).isFalse();
      assertThat(thrown.get()).isEqualTo(calls.size());
    } finally {
      allowInFlightToComplete.countDown();
    }
    reader.join(5000);
    disposer.join(5000);
    assertThat(reader.isAlive()).isFalse();
    assertThat(disposer.isAlive()).isFalse();
  }

  @Test
  public void testConcurrentDisposeWaitsForPendingDispose() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    AtomicInteger disposeCount = new AtomicInteger(0);
    AtomicInteger disposeCountWhenSecondReturned = new AtomicInteger(-1);
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    Thread firstDisposer =
        new Thread(() -> lifecycleLock.dispose(ptr -> disposeCount.incrementAndGet()));
    CountDownLatch secondReturned = new CountDownLatch(1);
    Thread secondDisposer =
        new Thread(
            () -> {
              lifecycleLock.dispose(ptr -> disposeCount.incrementAndGet());
              disposeCountWhenSecondReturned.set(disposeCount.get());
              secondReturned.countDown();
            });
    try {
      reader.start();
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      firstDisposer.start();
      waitUntilDisposeStarted(firstDisposer);
      secondDisposer.start();
      // The second dispose() must not return before the first one has disposed the object.
      assertThat(secondReturned.await(100, TimeUnit.MILLISECONDS)).isFalse();
    } finally {
      allowInFlightToComplete.countDown();
    }
    assertThat(secondReturned.await(5, TimeUnit.SECONDS)).isTrue();
    reader.join(5000);
    firstDisposer.join(5000);
    secondDisposer.join(5000);
    assertThat(disposeCountWhenSecondReturned.get()).isEqualTo(1);
    assertThat(disposeCount.get()).isEqualTo(1);
  }

  @Test
  public void testDisposeFromDisposerDoesNotRecurse() {
    AtomicInteger disposeCount = new AtomicInteger(0);
    lifecycleLock.dispose(
        ptr -> {
          disposeCount.incrementAndGet();
          lifecycleLock.dispose(p -> disposeCount.incrementAndGet());
        });
    assertThat(disposeCount.get()).isEqualTo(1);
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testThrowingDisposerStillDisposes() {
    try {
      lifecycleLock.dispose(
          ptr -> {
            throw new IllegalArgumentException();
          });
      fail("Expected IllegalArgumentException");
    } catch (IllegalArgumentException e) {
      // Expected.
    }
    assertThat(lifecycleLock.isDisposed()).isTrue();
    AtomicInteger disposeCount = new AtomicInteger(0);
    lifecycleLock.dispose(ptr -> disposeCount.incrementAndGet());
    assertThat(disposeCount.get()).isEqualTo(0);
  }

  @Test
  public void testNestedCallDuringPendingDisposeSucceeds() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch disposeStarted = new CountDownLatch(1);
    AtomicReference<String> nestedResult = new AtomicReference<>();
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(disposeStarted);
                      nestedResult.set(lifecycleLock.callOrDefault(() -> "alive", "disposed"));
                    }));
    Thread disposer = new Thread(() -> lifecycleLock.dispose(ptr -> {}));
    try {
      reader.start();
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      disposer.start();
      waitUntilDisposeStarted(disposer);
    } finally {
      disposeStarted.countDown();
    }
    reader.join(5000);
    disposer.join(5000);
    assertThat(reader.isAlive()).isFalse();
    assertThat(disposer.isAlive()).isFalse();
    assertThat(nestedResult.get()).isEqualTo("alive");
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposerCanCallIntoObjectDuringDispose() {
    AtomicReference<String> result = new AtomicReference<>();
    lifecycleLock.dispose(
        ptr -> result.set(lifecycleLock.callOrDefault(() -> "alive", "disposed")));
    assertThat(result.get()).isEqualTo("alive");
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposeNotOnWebRtcThreadRunsDisposerOnCallingThread() {
    AtomicReference<Thread> disposerThread = new AtomicReference<>();
    lifecycleLock.dispose(
        ptr -> disposerThread.set(Thread.currentThread()), /* onWebRtcThread= */ false);
    assertThat(disposerThread.get()).isSameInstanceAs(Thread.currentThread());
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposeOnWebRtcThreadDoesNotWaitForInFlightCall() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    CountDownLatch disposed = new CountDownLatch(1);
    AtomicReference<Thread> disposerThread = new AtomicReference<>();
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    reader.start();
    try {
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      lifecycleLock.dispose(
          ptr -> {
            disposerThread.set(Thread.currentThread());
            disposed.countDown();
          },
          /* onWebRtcThread= */ true);
      // New calls fail right away, while the disposal waits for the call on the teardown thread.
      assertThat(lifecycleLock.isDisposed()).isTrue();
      assertThat(disposed.await(100, TimeUnit.MILLISECONDS)).isFalse();
    } finally {
      allowInFlightToComplete.countDown();
    }
    assertThat(disposed.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(disposerThread.get()).isNotSameInstanceAs(Thread.currentThread());
    assertThat(lifecycleLock.isDisposed()).isTrue();
    reader.join(5000);
    assertThat(reader.isAlive()).isFalse();
  }

  @Test
  public void testDisposeWaitsForPendingDisposeOnWebRtcThread() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    AtomicInteger disposeCount = new AtomicInteger(0);
    AtomicInteger disposeCountWhenReturned = new AtomicInteger(-1);
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    CountDownLatch disposeReturned = new CountDownLatch(1);
    Thread disposer =
        new Thread(
            () -> {
              lifecycleLock.dispose(
                  ptr -> disposeCount.incrementAndGet(), /* onWebRtcThread= */ false);
              disposeCountWhenReturned.set(disposeCount.get());
              disposeReturned.countDown();
            });
    try {
      reader.start();
      assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();
      lifecycleLock.dispose(ptr -> disposeCount.incrementAndGet(), /* onWebRtcThread= */ true);
      disposer.start();
      // The dispose on an application thread must not return before the object is disposed.
      assertThat(disposeReturned.await(100, TimeUnit.MILLISECONDS)).isFalse();
    } finally {
      allowInFlightToComplete.countDown();
    }
    assertThat(disposeReturned.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(disposeCountWhenReturned.get()).isEqualTo(1);
    reader.join(5000);
    disposer.join(5000);
    assertThat(disposeCount.get()).isEqualTo(1);
  }

  @Test
  public void testDisposeInsideCallIsDeferred() throws Exception {
    CountDownLatch disposed = new CountDownLatch(1);
    lifecycleLock.run(
        () -> {
          lifecycleLock.dispose(ptr -> disposed.countDown(), /* onWebRtcThread= */ false);
          // The disposal can't run until this call has finished.
          assertThat(disposed.getCount()).isEqualTo(1);
        });
    assertThat(disposed.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposeOnTeardownThreadLastRunsAfterOtherRequests() throws Exception {
    // Occupy the shared teardown thread with an unrelated disposer.
    NativeLifecycleLock blockingLock = new NativeLifecycleLock("BlockingClass", FAKE_PTR);
    CountDownLatch blockingDisposerStarted = new CountDownLatch(1);
    CountDownLatch releaseBlockingDisposer = new CountDownLatch(1);
    blockingLock.disposeOnTeardownThread(
        ptr -> {
          blockingDisposerStarted.countDown();
          ThreadUtils.awaitUninterruptibly(releaseBlockingDisposer);
        },
        /* waitForCompletion= */ false);
    List<String> order = Collections.synchronizedList(new ArrayList<>());
    CountDownLatch lastDone = new CountDownLatch(1);
    try {
      assertThat(blockingDisposerStarted.await(5, TimeUnit.SECONDS)).isTrue();
      NativeLifecycleLock lastLock = new NativeLifecycleLock("LastClass", FAKE_PTR);
      lastLock.disposeOnTeardownThreadLast(
          ptr -> {
            order.add("last");
            lastDone.countDown();
          },
          /* waitForCompletion= */ false);
      NativeLifecycleLock otherLock = new NativeLifecycleLock("OtherClass", FAKE_PTR);
      otherLock.disposeOnTeardownThread(ptr -> order.add("other"), /* waitForCompletion= */ false);
      lifecycleLock.dispose(ptr -> order.add("deferred"), /* onWebRtcThread= */ true);
    } finally {
      // Unblocks the shared teardown thread even if an assertion failed, so that later tests
      // don't hang.
      releaseBlockingDisposer.countDown();
    }
    assertThat(lastDone.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(order).containsExactly("other", "deferred", "last").inOrder();
  }

  @Test
  public void testDisposeOnTeardownThreadWaitsForDisposer() {
    AtomicLong disposedPtr = new AtomicLong(0);
    AtomicReference<Thread> disposerThread = new AtomicReference<>();
    lifecycleLock.disposeOnTeardownThread(
        ptr -> {
          disposedPtr.set(ptr);
          disposerThread.set(Thread.currentThread());
        },
        /* waitForCompletion= */ true);
    assertThat(disposedPtr.get()).isEqualTo(FAKE_PTR);
    assertThat(disposerThread.get()).isNotSameInstanceAs(Thread.currentThread());
    assertThat(lifecycleLock.isDisposed()).isTrue();
  }

  @Test
  public void testDisposeOnTeardownThreadIsIdempotent() {
    AtomicInteger disposeCount = new AtomicInteger(0);
    lifecycleLock.disposeOnTeardownThread(
        ptr -> disposeCount.incrementAndGet(), /* waitForCompletion= */ true);
    lifecycleLock.disposeOnTeardownThread(
        ptr -> disposeCount.incrementAndGet(), /* waitForCompletion= */ true);
    assertThat(disposeCount.get()).isEqualTo(1);
  }

  @Test
  public void testDisposeOnTeardownThreadWaitsForInFlightCall() throws Exception {
    CountDownLatch inFlightStarted = new CountDownLatch(1);
    CountDownLatch allowInFlightToComplete = new CountDownLatch(1);
    CountDownLatch disposed = new CountDownLatch(1);
    Thread reader =
        new Thread(
            () ->
                lifecycleLock.run(
                    () -> {
                      inFlightStarted.countDown();
                      ThreadUtils.awaitUninterruptibly(allowInFlightToComplete);
                    }));
    reader.start();
    assertThat(inFlightStarted.await(5, TimeUnit.SECONDS)).isTrue();

    lifecycleLock.disposeOnTeardownThread(
        ptr -> disposed.countDown(), /* waitForCompletion= */ false);
    assertThat(disposed.await(100, TimeUnit.MILLISECONDS)).isFalse();

    allowInFlightToComplete.countDown();
    assertThat(disposed.await(5, TimeUnit.SECONDS)).isTrue();
    reader.join(5000);
  }

  @Test
  public void testDisposeOnTeardownThreadWaitsForPendingDisposer() throws Exception {
    CountDownLatch disposerStarted = new CountDownLatch(1);
    CountDownLatch releaseDisposer = new CountDownLatch(1);
    AtomicInteger disposeCount = new AtomicInteger(0);
    lifecycleLock.disposeOnTeardownThread(
        ptr -> {
          disposerStarted.countDown();
          ThreadUtils.awaitUninterruptibly(releaseDisposer);
          disposeCount.incrementAndGet();
        },
        /* waitForCompletion= */ false);
    CountDownLatch secondRequestReturned = new CountDownLatch(1);
    Thread waiter =
        new Thread(
            () -> {
              lifecycleLock.disposeOnTeardownThread(
                  ptr -> disposeCount.incrementAndGet(), /* waitForCompletion= */ true);
              secondRequestReturned.countDown();
            });
    try {
      assertThat(disposerStarted.await(5, TimeUnit.SECONDS)).isTrue();
      assertThat(lifecycleLock.isDisposed()).isTrue();
      waiter.start();
      // A request that waits must not return before the pending disposer has finished.
      assertThat(secondRequestReturned.await(100, TimeUnit.MILLISECONDS)).isFalse();
    } finally {
      // Unblocks the shared teardown thread even if an assertion failed, so that later tests
      // don't hang.
      releaseDisposer.countDown();
    }
    assertThat(secondRequestReturned.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(disposeCount.get()).isEqualTo(1);
    waiter.join(5000);
  }

  @Test
  public void testDisposeOnTeardownThreadDoesNotWaitAfterCompletion() throws Exception {
    lifecycleLock.disposeOnTeardownThread(ptr -> {}, /* waitForCompletion= */ true);

    // Occupy the shared teardown thread with an unrelated disposer.
    NativeLifecycleLock otherLock = new NativeLifecycleLock("OtherClass", FAKE_PTR);
    CountDownLatch otherDisposerStarted = new CountDownLatch(1);
    CountDownLatch releaseOtherDisposer = new CountDownLatch(1);
    otherLock.disposeOnTeardownThread(
        ptr -> {
          otherDisposerStarted.countDown();
          ThreadUtils.awaitUninterruptibly(releaseOtherDisposer);
        },
        /* waitForCompletion= */ false);
    CountDownLatch repeatedRequestReturned = new CountDownLatch(1);
    Thread repeater =
        new Thread(
            () -> {
              lifecycleLock.disposeOnTeardownThread(ptr -> {}, /* waitForCompletion= */ true);
              repeatedRequestReturned.countDown();
            });
    try {
      assertThat(otherDisposerStarted.await(5, TimeUnit.SECONDS)).isTrue();
      repeater.start();
      // A repeated request returns without waiting for the unrelated disposer.
      assertThat(repeatedRequestReturned.await(5, TimeUnit.SECONDS)).isTrue();
    } finally {
      // Unblocks the shared teardown thread even if an assertion failed, so that later tests
      // don't hang.
      releaseOtherDisposer.countDown();
    }
    repeater.join(5000);
  }

  @Test
  public void testDisposeOnTeardownThreadDoesNotWaitInsideCall() throws Exception {
    CountDownLatch disposed = new CountDownLatch(1);
    lifecycleLock.run(
        () -> {
          lifecycleLock.disposeOnTeardownThread(
              ptr -> disposed.countDown(), /* waitForCompletion= */ true);
          // The disposer can't run until this call has finished.
          assertThat(disposed.getCount()).isEqualTo(1);
        });
    assertThat(disposed.await(5, TimeUnit.SECONDS)).isTrue();
  }

  @Test
  public void testDisposerCanCallIntoDisposedObject() {
    AtomicReference<String> result = new AtomicReference<>();
    lifecycleLock.disposeOnTeardownThread(
        ptr -> result.set(lifecycleLock.callOrDefault(() -> "alive", "disposed")),
        /* waitForCompletion= */ true);
    assertThat(result.get()).isEqualTo("disposed");
  }

  @Test
  public void testDisposeOnTeardownThreadRunsDisposersInOrder() throws Exception {
    NativeLifecycleLock otherLock = new NativeLifecycleLock("OtherClass", FAKE_PTR);
    List<String> order = Collections.synchronizedList(new ArrayList<>());
    CountDownLatch firstStarted = new CountDownLatch(1);
    CountDownLatch releaseFirst = new CountDownLatch(1);
    CountDownLatch secondDone = new CountDownLatch(1);
    lifecycleLock.disposeOnTeardownThread(
        ptr -> {
          firstStarted.countDown();
          ThreadUtils.awaitUninterruptibly(releaseFirst);
          order.add("first");
        },
        /* waitForCompletion= */ false);
    assertThat(firstStarted.await(5, TimeUnit.SECONDS)).isTrue();
    otherLock.disposeOnTeardownThread(
        ptr -> {
          order.add("second");
          secondDone.countDown();
        },
        /* waitForCompletion= */ false);

    releaseFirst.countDown();
    assertThat(secondDone.await(5, TimeUnit.SECONDS)).isTrue();
    assertThat(order).containsExactly("first", "second").inOrder();
  }

  @Test
  public void testCallsFailOnceDisposeOnTeardownThreadIsQueued() throws Exception {
    // Occupy the shared teardown thread with an unrelated disposer.
    NativeLifecycleLock otherLock = new NativeLifecycleLock("OtherClass", FAKE_PTR);
    CountDownLatch otherDisposerStarted = new CountDownLatch(1);
    CountDownLatch releaseOtherDisposer = new CountDownLatch(1);
    otherLock.disposeOnTeardownThread(
        ptr -> {
          otherDisposerStarted.countDown();
          ThreadUtils.awaitUninterruptibly(releaseOtherDisposer);
        },
        /* waitForCompletion= */ false);
    CountDownLatch disposed = new CountDownLatch(1);
    try {
      assertThat(otherDisposerStarted.await(5, TimeUnit.SECONDS)).isTrue();
      lifecycleLock.disposeOnTeardownThread(
          ptr -> disposed.countDown(), /* waitForCompletion= */ false);
      // The request is still queued, but new calls already fail.
      assertThat(disposed.getCount()).isEqualTo(1);
      assertThat(lifecycleLock.isDisposed()).isTrue();
      assertThat(lifecycleLock.callOrDefault(() -> "alive", "disposed")).isEqualTo("disposed");
    } finally {
      // Unblocks the shared teardown thread even if an assertion failed, so that later tests
      // don't hang.
      releaseOtherDisposer.countDown();
    }
    assertThat(disposed.await(5, TimeUnit.SECONDS)).isTrue();
  }

  // Waits until a dispose has started on `disposer` and it waits for calls in progress.
  private void waitUntilDisposeStarted(Thread disposer) throws InterruptedException {
    for (int i = 0;
        i < 500 && !(lifecycleLock.isDisposed() && disposer.getState() == Thread.State.WAITING);
        ++i) {
      Thread.sleep(10);
    }
    assertThat(lifecycleLock.isDisposed()).isTrue();
    assertThat(disposer.getState()).isEqualTo(Thread.State.WAITING);
  }
}
