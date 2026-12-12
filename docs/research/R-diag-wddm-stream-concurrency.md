# Research note, Claude Haiku, 2026-12-11; sources quoted word for word; not a test

## What this is

Web research only. No code was run and nothing was measured.
The question: on Windows with WDDM and HAGS off, do two CUDA streams in one context
run kernels at the same time? Our observation says no. Stream 2's one-block kernel
waits for stream 1's 50 ms kernel to end. A kernel in a second context gets the GPU
after about 26 to 38 ms (time slicing). A stream wait on stream 1 blocks stream 2 too.

Sources read in full unless marked. Forum pages show posts without staff badges in
most cases, so "NVIDIA staff" is not confirmed for any forum author below.

## Question 1: Are kernels from different streams in one context not concurrent under WDDM?

**Found: partly. Forum evidence supports it. The official guide does not mention WDDM.**

CUDA Programming Guide v13.5, section 4.9.5.1 "Impact on Concurrent Kernel Execution"
(lazy loading page). URL: https://docs.nvidia.com/cuda/cuda-programming-guide/04-special-topics/lazy-loading.html
- "Some programs incorrectly assume that concurrent kernel execution is guaranteed."
- "A deadlock can occur if cross-kernel synchronization is required, but kernel execution has been serialized."
- Verdict: does not address WDDM. It says concurrency is not guaranteed.

Same page, introduction and section 4.9.4.1 (lazy loading):
- "As of CUDA 12.3 lazy loading is enabled by default on all platforms."
- "preload all kernels that you hope to execute concurrently prior to launching them"
- Change history, CUDA 12.3 row: "Lazy loading performance improved. Now enabled by default for Windows."
- Verdict: does not address the observation directly. It is a possible confound (see below).

CUDA Programming Guide v13.5, section 2.5 "Asynchronous Execution".
URL: https://docs.nvidia.com/cuda/cuda-programming-guide/02-basics/asynchronous-execution.html
- "the runtime will select a task to execute from the streams that have work available"
- "The actual concurrency achieved is dependent on available hardware resources and compute-capabilities."
- Section 2.5.8: "Two operations from different streams cannot run concurrently if any CUDA operation on the NULL stream is submitted"
- Verdict: does not address WDDM. It says concurrency depends on hardware.

Forum thread, "Unexpected Synchronization Behavior in Windows vs. Linux for CUDA Async Operations with Multiple Streams", March 12-13, 2025.
URL: https://forums.developer.nvidia.com/t/unexpected-synchronization-behavior-in-windows-vs-linux-for-cuda-async-operations-with-multiple-streams/326845
- Original post (yee-loon.kok, March 12, 2025): "Operations on different streams run concurrently"
- njuffa (March 12, 2025): "To overcome the high overhead inherent in the WDDM driver, the CUDA driver may use batching of commands sent to the GPU,"
- njuffa (March 12, 2025): "The CUDA driver working on top of WDDM has little direct control over the GPU"
- yee-loon.kok (March 13, 2025): "I'm using an RTX 6000 Ada Generation, which defaults to WDDM driver mode."
- yee-loon.kok (March 13, 2025): "After switching to TCC mode using `nvidia-smi.exe`, the issue was resolved."
- Verdict: supports. Same symptom class (streams serialized on WDDM, fixed by TCC). Forum post, not official. Figures were images and could not be read.

Forum thread, "Kernels not running concurrently in different dedicated streams", April 28-29, 2025.
URL: https://forums.developer.nvidia.com/t/kernels-not-running-concurrently-in-different-dedicated-streams/331723
- Reply (Robert_Crovella, April 28, 2025): "WDDM behavior can sometimes make achieving the desired concurrency scenarios somewhat difficult to witness."
- Reply (Robert_Crovella, April 28, 2025): "Lazy module loading is in effect by default on Windows on CUDA versions 12.3 and newer."
- Reply (sunil.mallavarapu, April 29, 2025): "Checking for a global flag in the first call before actually launching the kernels has fixed my issue"
- Verdict: supports that WDDM hides concurrency. Also shows lazy loading as a cause of serialization. Relevant to our setup, since the user's kernels may be loaded on first use.

Forum thread, "Does cudaLaunchHostFunc block work added to all streams?", March 2021 to April 2021.
URL: https://forums.developer.nvidia.com/t/does-cudalaunchhostfunc-block-work-added-to-all-streams/170259
- Robert_Crovella (March 8, 2021): "you may be running into wddm command batching."
- njuffa (March 9, 2021): "in my experience it is not possible to reliably influence or control the batching mechanism"
- aous72 (April 27, 2021), quoting a reply that the page does not name: "blocked by cudaLaunchHostFunc only when Hardware-accelerated GPU scheduling is off"
- Same quote: "A workaround for you is to switch to HW accelerated scheduling, which will remove the serialization"
- Verdict: supports. Shows WDDM batching blocking other streams with HAGS off. Different API from ours, same pattern.

Forum thread, "Kernels launched by multiple host threads get serialized by cudaStreamSynchronize(0) when --default-stream per-thread", March 2019 to June 2021.
URL: https://forums.developer.nvidia.com/t/kernels-launched-by-multiple-host-threads-get-serialized-by-cudastreamsynchronize-0-when-default/71236
- Robert_Crovella (March 8, 2019): "I generally advise against trying to achieve much in the way of concurrency on windows WDDM"
- Robert_Crovella (March 8, 2019): "I acknowledge you see a difference in behavior on windows (WDDM)."
- chao.jia (June 11, 2021): "The problem of kernels getting serialized can be solved by enabling Hardware-accelerated GPU scheduling."
- Verdict: supports (the advice against WDDM concurrency). Forum post, not official. The thread title is about a different cause, so this is a weak match.

Not found: an official NVIDIA statement that kernels in one context never overlap under WDDM.
Not found: Stack Overflow answers on this exact point. I did not search Stack Overflow, so this is a gap.

Verdict for Q1: Supports the observation in forum posts. No official statement. The guide says concurrency is not guaranteed and depends on hardware.

## Question 2: Does HAGS change this?

**Found: anecdotal and mixed. No NVIDIA or Microsoft statement about CUDA hardware queues or user-mode submission.**

Microsoft DirectX devblog, "Hardware Accelerated GPU Scheduling", June 30, 2020 (byline Steve Pronovost).
URL: https://devblogs.microsoft.com/directx/hardware-accelerated-gpu-scheduling/
- "They submitted to a global queue where it was executed in a strict “first to submit, first to execute” fashion."
- "Windows can now offload most of GPU scheduling to a dedicated GPU-based scheduling processor."
- "Windows continues to control prioritization and decide which applications have priority among contexts."
- Verdict: does not address the observation. It describes scheduling on a GPU processor, not extra hardware queues for streams. Its "among contexts" line is relevant to the 26-38 ms context time slicing.
- Not read: the settings screenshot (an image). The comment thread was partly unloaded.

Forum thread, "Fewer concurrent kernels with Hardware Accelerated GPU Scheduling (HAGS)", August 2023.
URL: https://forums.developer.nvidia.com/t/fewer-concurrent-kernels-with-hardware-accelerated-gpu-scheduling-hags/263495
- CU_Steve (August 17, 2023): "With WDDM, my program reports a maximum of 32 concurrent kernels, which is to be expected for my GPU, a GTX 1070 Ti."
- CU_Steve (August 17, 2023): "Bad news: The maximum number of concurrent kernels drops to 8."
- Verdict: contradicts the idea that HAGS always helps. This user saw HAGS reduce concurrency.

Forum threads (chao.jia 2021; the cudaLaunchHostFunc thread 2021) say HAGS on removed the serialization in their tests.
- Verdict: supports that HAGS can help. Anecdotal.

Summary for Q2: HAGS is OFF in our observation. Forum reports go both ways. No source says HAGS turns on multiple hardware queues for CUDA.

## Question 3: Does cuStreamWaitValue32 on one stream block other streams in the same context?

**Found: no direct report. The docs say the wait blocks work ordered after it. They also warn about hidden ordering.**

CUDA Driver API, section 6.37 "Stream Memory Operations" (v13.5).
URL: https://docs.nvidia.com/cuda/cuda-driver-api/cuda_driver_api/group__CUDA__MEMOP.html
- "Enqueues a synchronization of the stream on the given memory location."
- "Work ordered after the operation will block until the given condition on the memory is satisfied."
- "Improper use of this API may deadlock the application."
- "Synchronization ordering established through this API is not visible to CUDA."
- "CUDA tasks that are (even indirectly) ordered by this API should also have that order expressed ... with CUDA-visible dependencies such as events."
- "This ensures that the scheduler does not serialize them in an improper order."
- Verdict: does not address the observation. The docs say the wait blocks work after it in its own stream. Nothing about other streams. The last quote hints that the scheduler can serialize work it cannot see the order of, which fits our case.
- Not read: the flag-type page and the linked functions (only linked, not included).

Forum thread, "cuStreamWaitValue32 and cuStreamWriteValue32 blocking issue", April 12, 2024.
URL: https://forums.developer.nvidia.com/t/custreamwaitvalue32-and-custreamwritevalue32-blocking-issue/289373
- xxc (April 12, 2024): "The following code is forever spinning. Here is the minimal example."
- Robert_Crovella (April 12, 2024): "I have tried two three different machines, and the code runs without deadlock in each case."
- Verdict: does not address cross-stream blocking. It is a hang in one stream, and the reporter says it happens on an A30.
- Not read: a second related thread "Deadlock when using cuStreamWaitValue32/cuStreamWriteValue32 for async cross-stream ordering" (title only, its content was not fetched).

Verdict for Q3: Not found. The closest related facts are the docs' deadlock and hidden-ordering warnings and the cudaLaunchHostFunc thread (Q1).

## Question 4: CUDA_DEVICE_MAX_CONNECTIONS under WDDM

**Found: the docs say nothing about WDDM. They do describe a false-dependency serialization mechanism that may fit.**

CUDA Programming Guide v13.5, section 5.2 "CUDA Environment Variables".
URL: https://docs.nvidia.com/cuda/cuda-programming-guide/05-appendices/environment-variables.html
- "The environment variable controls the number of concurrent compute and copy engine connections (work queues),"
- "If independent GPU tasks, namely kernels or copy operations launched from different CUDA streams,"
- "map to the same work queue, a false dependency is created which can lead to GPU work serialization, since the same underlying resource(s) are used."
- "To reduce the probability of such false dependencies, it is recommended that the work queue count,"
- "controlled via this environment variable, be greater than or equal to the number of active CUDA streams per context."
- "Possible Values: 1 to 32 connections, default is 8 (assumes no MPS)"
- Verdict: does not address WDDM. It supports the idea that streams can be serialized by shared work queues. With only 2 streams and a default of 8 connections, this alone would not explain our result, but the user can check it.
- The page does not mention WDDM or the Windows driver model. The only Windows reference is the cache path.

Forum thread, "Fewer concurrent kernels with Hardware Accelerated GPU Scheduling (HAGS)", August 18, 2023 (see Q2 link).
- Greg (August 18, 2023): "The CUDA driver by default creates 8 connections to the GPU."
- Greg (August 18, 2023): "Creating more than 8 compute streams results in multiple streams interleaving on the same connection."
- Greg (August 18, 2023): "Set the environment variable CUDA_DEVICE_MAX_CONNECTIONS to 32 to increase the connections to the maximum value."
- CU_Steve (August 18, 2023): "I changed the environment variable as you suggested and it worked."
- Verdict: does not address WDDM directly. It shows that the connection count can change concurrency. This thread is about 48 streams, not 2.

Not found: any source that says CUDA_DEVICE_MAX_CONNECTIONS behaves differently under WDDM versus TCC.

## Other leads for the user (not verified)

1. Lazy loading. The docs and forum say the first use of a kernel can load its module late (default since CUDA 12.3). Our kernels could be loaded at first launch. The docs advise preloading kernels before concurrency tests. The user may want to check whether the kernel modules were loaded before the timed run. The CUDA driver has cuModuleGetLoadingMode for this.
2. Windows Nsight trace. The Nsight CUDA Concurrent Kernel Trace page returned HTTP 404 and could not be read.
3. The CUDA Best Practices Guide was not fetched. Not checked.
4. Forum threads listed as related but not read: "Concurrent Memory Transfers Broken After Upgrading from Windows 10 to Windows 11" (https://forums.developer.nvidia.com/t/concurrent-memory-transfers-broken-after-upgrading-from-windows-10-to-windows-11/333298) and "Increased time to synchronize streams via event record/wait when HAGS is enabled" (February 2024, title only).

## Gaps

- Stack Overflow: not searched.
- CUDA_LAUNCH_BLOCKING and "command buffer batching" as exact phrases: not searched directly. The batching quotes above came from the forum threads.
- Images in forum posts and docs were not readable.
- No official NVIDIA or Microsoft text says WDDM serializes kernels across streams in one context.
