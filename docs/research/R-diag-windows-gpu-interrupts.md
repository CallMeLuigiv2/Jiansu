# Research: GPU interrupts, WDDM sync, and host-function latency on Windows

Date: 2026-12-11
Scope: web research only. No programs run. No files edited except this report.

How to read this report:
- "SAID:" means a direct quote from the source. The quote is exact unless marked "(summary)".
- "INFERENCE:" means my own reasoning from the sources. It is not in the source.
- "NOT FOUND:" means I searched and found nothing usable.
- Quotes marked "(search snippet)" come from a search result preview. I did not open the full page.

Short version: there is almost no official NVIDIA material on these exact points. Most of what exists is forum posts. Microsoft docs give the most solid facts about interrupts and fences.

---

## A. NVIDIA GPU interrupts and ISR/DPC time on Windows (nvlddmkm)

### A1. Microsoft: interrupt affinity and default policy (fetched)

Source: https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/interrupt-affinity-and-priority (updated 2025-03-25)

- SAID: "The affinity policy can be specified in the device's INF file or registry settings. Administrators can use the registry to set an affinity policy for an interrupt."
- SAID: "Administrators can set the following entries under the **\Interrupt Management\Affinity Policy** registry key:"
- SAID: "**DevicePolicy** is a REG\_DWORD value that specifies an affinity policy. For possible values and their meanings, see IRQ\_DEVICE\_POLICY. Microsoft recommends using the default policy if applicable."
- SAID: "If **DevicePolicy** is 0x04 (**IrqPolicySpecifiedProcessors**), then this mask specifies a set of processors to assign the device's interrupts to." (This is about the AssignmentSetOverride value.)
- SAID: "A driver's INF file can provide default settings for the registry values."
- INFERENCE: The page does not say which CPU is the default. It only says the default is the enum value for "machine default". So the claim "default is CPU 0" is not supported by this page.

### A2. Default policy enum (search snippet only)

Source: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ne-wdm-_irq_device_policy (not opened)

- SAID (search snippet, summary): the enum's zero value is IrqPolicyMachineDefault, meaning the device does not require any particular assignment of interrupts to processors.
- INFERENCE: "machine default" leaves the choice to Windows. It does not say CPU 0.

### A3. Is CPU 0 the default, and can it be moved?

- NOT FOUND: No Microsoft page says CPU 0 is the default target for a GPU's MSI.
- NOT FOUND: No NVIDIA page says whether nvlddmkm honours the Affinity Policy registry key.
- NOT FOUND: No NVIDIA doc on MSI mode or interrupt rates on Windows.
- Microsoft's own examples that pin interrupts to CPU 0 are code samples, not defaults. The search summary of the WDF samples said: "The WDF samples use AFFINITY_MASK(n) ... with a mask of 0, which pins the interrupt to processor 0 with the specified-processors policy. Treat this as an example, not a system default." (search snippet summary; the sample code was not opened.)

### A4. Forum reports: nvlddmkm DPC and CPU 0 load (anecdotal)

Sources (search results, pages not all opened):
- https://forums.tomshardware.com/threads/high-nvlddmkm-sys-dpc-count-and-execution-ms.3801386
- https://learn.microsoft.com/en-us/answers/a/5851618 (search snippet: "Highest DPC routine execution time: nvlddmkm.sys" on driver 461.40)
- https://forums.developer.nvidia.com/t/driver-version-516-94-introduces-high-dpc-latency-and-serious-audio-problems/238290

- SAID (search summary): "Users commonly move the GPU's interrupt to a less busy core with Microsoft's Interrupt Affinity tool."
- SAID (search summary, a Tom's Hardware poster): "the whole Interrupt Affinity Policy Tool only made my computer worse so I just reverted back to normal."
- INFERENCE: These are anecdotes. They show that high nvlddmkm DPC time on CPU 0 is a known complaint. They do not show a fix that works for everyone.

### A5. MSI mode (anecdotal only)

Source: https://forums.tomshardware.com/threads/high-latency-and-audio-stutter-when-gaming.3845071 and https://techpowerup.com (forum threads; search snippets only)

- SAID (search summary): "Some guides suggest switching the GPU to message-signaled interrupts (MSI) mode, using a tool such as MSI utility v3, alongside the affinity change."
- SAID (search summary): "the NVIDIA driver can reset the setting, so device still works in default mode because nvidia driver reset it."
- NOT FOUND: No NVIDIA or Microsoft statement that MSI mode fixes nvlddmkm load.

### A6. When does the GPU raise an interrupt?

- SAID (Microsoft, WDDM 2.x monitored fence, fetched): "GPU signal of a monitored value by writing to the monitored fence GPU VA and raising a monitored fence signaled interrupt to notify the CPU of the value update." Source: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/native-gpu-fence-objects
- SAID (same page): "The GPU's context management processor (CMP) conditionally raises a CPU interrupt only if the new fence value is greater than the monitored value."
- SAID (same page, WDDM 3.2 section): "Conditional interrupt notification only for GPU fence signals that have CPU waiters."
- INFERENCE: A stream that repeatedly waits on a host flag or writes a value can cause many fence-related events. The interrupt count you saw (40-45k/s) could come from fence signals that the CPU side has to service. This is a guess. The Microsoft page does not mention cuStreamWaitValue32 or CUDA.
- NOT FOUND: No NVIDIA doc lists which CUDA operations raise interrupts.

### A7. Does NVIDIA honour the affinity policy? NOT FOUND.

---

## B. WDDM sync between copy engine and compute engine in one stream

### B1. WDDM 2.x fence model (fetched, Microsoft)

Source: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/native-gpu-fence-objects

- SAID: "What wasn't supported was a native on-the-GPU wait for a monitored fence value. Instead, the OS held GPU work that depends on the waited value on the CPU. It only released this work to the GPU when the value is signaled."
- SAID: "Starting in WDDM 3.2, the monitored fence object was extended to support the following added features: GPU wait on a monitored fence value, which allows for high performance engine-to-engine synchronization without requiring a CPU roundtrip."
- SAID: "This feature is supported starting in Windows 11, version 24H2 (WDDM 3.2)."
- INFERENCE: On WDDM 2.x (the case for an RTX 4070 on Windows 11 with HAGS off, unless the driver uses this path for CUDA streams), a GPU-side wait on a fence value is not native. The OS may hold dependent work on the CPU. This would fit a 115-185 us gap between copy and kernel. It is an inference. The page is about the WDDM fence object in general, not about CUDA copies. I could not confirm that CUDA uses this path.
- NOTE: This page is written for display/graphics driver developers. It is not a CUDA doc.

### B2. Software queue and batching in the CUDA driver under WDDM (forum, old)

Source: https://forums.developer.nvidia.com/t/is-wddm-causing-this/29903 (posts dated June 2013)

- SAID (NVIDIA forum staff reply, "Greg", 2013): "The CUDA driver has a software queue for WDDM devices" and "to reduce the average overhead of submitting command buffers to the WDDM KMD driver."
- SAID (same reply): "Only work submitted in the same command buffer can run concurrently."
- SAID (same reply): "cudaEventQuery(0) can be called to flush the software queue."
- SAID (same reply): "I do not recommend calling cudaEventQuery after each launch as this will introduce even more overhead."
- SAID (same reply): "Nsight VSE 3.0 contains a feature to trace the depth of the software queue and the hardware queue."
- Caveat: this is from 2013 and the tools are old. Newer CUDA and HAGS modes may differ.
- INFERENCE: The batching fits the observed 115-185 us per copy-then-kernel gap. A small copy may sit in the software queue until a flush. Only the flush timing would show this. Test with Nsight Systems and try cudaEventQuery(0) after the copy as a probe.

### B3. Copy and compute concurrency on Windows 11 (forum, unresolved)

Source: https://forums.developer.nvidia.com/t/concurrent-memory-transfers-broken-after-upgrading-from-windows-10-to-windows-11/333298

- SAID (poster): "Host-to-Device and Device-to-Host transfers no longer run concurrently as they did before."
- SAID (poster): "I've tried options #2 and #3, but unfortunately, they didn't resolve the issue."
- The thread has no NVIDIA staff reply and no HAGS setting. It is on a single RTX 6000 that can switch to TCC.
- INFERENCE: This is the closest match I found to the copy/compute overlap problem on WDDM. It does not say why.

### B4. Small cudaMemcpyAsync latency on WDDM vs TCC vs Linux

- NOT FOUND: No NVIDIA doc or official measurement compares small cudaMemcpyAsync latency across WDDM, TCC, and Linux.
- Forum (search snippet only): one thread on cudaMemcpy2DToArrayAsync launch latency was left open. Source: https://forums.developer.nvidia.com/t/assessing-the-impact-of-high-launch-latency-in-cuda-applications/359452 (not opened)
- Forum (search summary): "One poster puts the kernel submission time on WDDM at roughly 15x that of Linux/TCC." Source: https://forums.developer.nvidia.com/t/very-slow-kernel-launches/37345 (not opened; treat as anecdotal)
- SAID (search summary): "Several threads report that switching to TCC mode removes most of the problem." Consumer GeForce cards cannot switch to TCC. Source: the Quadro/TCC thread, https://forums.developer.nvidia.com/t/which-gpu-for-best-performance-with-tcc-and-cuda-cores-no-tensors/313949 (search snippet)

---

## C. cudaLaunchHostFunc and cudaStreamAddCallback latency on Windows

### C1. HAGS off serializes streams (NVIDIA forum, with NVIDIA staff reply)

Source: https://forums.developer.nvidia.com/t/does-cudalaunchhostfunc-block-work-added-to-all-streams/170259 (fetched)

- SAID (original poster): "I noticed that enqueuing cudaLaunchHostFunc in stream0 will block newly added work in the other stream (i.e., stream1)."
- SAID (original poster, Windows, GTX 1660 Ti, CUDA 11.3, driver 466.11): "with Hardware-accelerated GPU scheduling (HAGS) off, cudaLaunchHostFunc serialized work on all streams, and with HAGS on, it did not."
- SAID (NVIDIA staff reply, per the thread): "We think the behavior now is expected." and the tasks on other streams are "blocked by cudaLaunchHostFunc only when Hardware-accelerated GPU scheduling is off".
- SAID (NVIDIA staff reply, per the thread): HAGS "will remove the serialization".
- SAID (Robert_Crovella, forum contributor, not confirmed staff): "you may be running into wddm command batching."
- SAID (njuffa, forum): "it is not possible to reliably influence or control the batching mechanism" under WDDM.
- INFERENCE: This matches your item 3. With HAGS off on your PC, host functions can block other streams. This is likely part of the slowdown you saw. The thread does not give latency numbers.

### C2. Latency numbers (forum, Linux, not Windows)

- SAID (original poster, Linux, A100/H100): "We can see here 12ms of overhead from CPU callback finish to stream 1 continue, where it does not happen every time." Source: https://forums.developer.nvidia.com/t/culaunchhostfunc-overhead-latency-usage-cpu-gpu-signaling/327066
- SAID (a post on H20 GPUs, Linux, driver 535.183.06): "With host callback: EV Duration: 561.792us" vs baseline "EV Duration: 510.176us". Source: https://forums.developer.nvidia.com/t/why-is-the-performance-of-cudalaunchhostfunc-low-and-what-are-the-optimization-strategies-or-alternative-solutions/306553
- INFERENCE: These are Linux numbers. They do not show Windows latency. Do not compare them directly with your 115-185 us.

### C3. Mechanism: thread, not interrupt (forum, not NVIDIA docs)

- Source: https://forums.developer.nvidia.com/t/culaunchhostfunc-overhead-latency-usage-cpu-gpu-signaling/327066 (fetched summary)
- SAID (page summary, speaker not verified): "The callbacks are launched in a thread. There is no guarantee as to how the OS will schedule that thread."
- SAID (search snippet, a forum user): "host funcs may be processed in a single extra CPU thread spun up by CUDA".
- NOT FOUND: No NVIDIA doc says whether cudaLaunchHostFunc uses an interrupt or an event. The NVIDIA runtime docs describe the API only.
- NOTE on the wording: the NVIDIA runtime docs say the older cudaStreamAddCallback "is slated for eventual deprecation and removal" and "consider using cudaLaunchHostFunc" if the callback need not run on device error. Source: https://docs.nvidia.com/cuda/archive/13.0.3/cuda-runtime-api/group__CUDART__STREAM.html (search snippet)
- NOTE: That same doc says the callback "will block later work in the stream until it is finished." (search snippet)

---

## D. NVIDIA docs on cuStreamWaitValue32 / stream memory operations

Source: https://docs.nvidia.com/cuda/cuda-driver-api/group__CUDA__MEMOP.html (fetched, Stream Memory Operations section)

- SAID: "Enqueues a synchronization of the stream on the given memory location."
- SAID: "Work ordered after the operation will block until the given condition on the memory is satisfied."
- SAID: "By default, the condition is to wait for (int32_t)(*addr - value) >= 0, a cyclic greater-or-equal."
- SAID: "Improper use of these APIs may deadlock the application."
- SAID: "Synchronization ordering established through these APIs is not visible to CUDA."
- SAID: "Support for the CU_STREAM_WAIT_VALUE_NOR flag can be queried with CU_DEVICE_ATTRIBUTE_CAN_USE_STREAM_WAIT_VALUE_NOR_V2."
- Windows / WDDM: NOT FOUND. The page does not mention Windows, WDDM, or interrupts.
- Linux-only: NOT FOUND in the current page. An old CUDA 9.2 archive page (search snippet, https://docs.nvidia.com/cuda/archive/9.2/cuda-driver-api/group__CUDA__MEMOP.html) said these operations were Linux-only at that time. That page is out of date.
- INFERENCE: The docs say the ordering is invisible to CUDA. That suggests CUDA's own dependency tracking (events) does not know about a wait-value. Use cudaEvents as well if you need CUDA-visible ordering.

---

## E. What hardware-accelerated GPU scheduling (HAGS) changes

### E1. Microsoft: purpose and tradeoff (fetched)

Source: https://devblogs.microsoft.com/directx/hardware-accelerated-gpu-scheduling/ (June 30, 2020)

- SAID: "We offload high frequency tasks to the GPU scheduling processor," (excerpt)
- SAID: "Although the new scheduler reduces the overhead of GPU scheduling," (excerpt)
- SAID: "There is a fundamental tension between latency reduction and submission/scheduling overhead."
- SAID: "We have always had a high-priority thread running on the CPU that coordinates," (excerpt; this describes the old model)
- INFERENCE: With HAGS on, some scheduling moves off the CPU. This may reduce CPU-side work per submission. The article does not say this changes interrupts or DPCs.
- NOT FOUND: The article does not mention interrupts, DPC time, or interrupt rate. I searched for this and found nothing usable.

### E2. CUDA effects of HAGS (NVIDIA forum)

- Source: https://forums.developer.nvidia.com/t/fewer-concurrent-kernels-with-hardware-accelerated-gpu-scheduling-hags/263495 (fetched, one user)
- SAID (user, GTX 1070 Ti, CUDA 12.2, Windows 10): "Good news: querying events and streams no longer affects the maximum number of concurrent kernels."
- SAID (user): "Bad news: The maximum number of concurrent kernels drops to 8."
- SAID (NVIDIA-side reply "Greg"): "The CUDA driver by default creates 8 connections to the GPU."
- INFERENCE: HAGS may change how CUDA batches submissions. One user's test is not a benchmark.
- Source for C1: HAGS removes the cudaLaunchHostFunc serialization (see C1).

### E3. Interrupt or DPC effect of HAGS

- NOT FOUND: No source I opened measures DPC or ISR change with HAGS on or off.
- Gap noted: a next search could try "HAGS DPC latency LatencyMon" or "WDDM hardware scheduling interrupts".

---

## Gaps and next steps

- No NVIDIA doc says what raises nvlddmkm interrupts, or how often.
- No Microsoft or NVIDIA doc says CPU 0 is the default GPU interrupt target.
- No source says nvlddmkm honours the Interrupt Affinity Policy key.
- No source gives Windows latency numbers for cudaMemcpyAsync or cudaLaunchHostFunc.
- The strongest leads for your PC:
  1. C1 (NVIDIA thread 170259): HAGS off serializes streams when using cudaLaunchHostFunc. Test HAGS on as a control.
  2. B1 (Microsoft native fence doc): on WDDM 2.x, GPU-side waits on fence values are not native. The OS may hold work on the CPU. This fits a copy-to-kernel gap. It is an inference.
  3. B2 (NVIDIA 2013 staff reply): the CUDA driver batches submissions on WDDM and flushes with cudaEventQuery(0). Test the flush effect with Nsight Systems.
  4. A6: the monitored-fence interrupt is the documented mechanism for GPU-to-CPU fence signals. Your 40-45k/s may match this. It is unproven for CUDA.
