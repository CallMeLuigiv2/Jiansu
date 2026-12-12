# R-diag: Windows scheduling research

Research note, Claude Haiku, 2026-12-11; sources quoted word for word; not a test.

Caveat: the quotes below were pulled by a web fetch tool that returns extracted text. They were not copied from a raw page dump. Check each quote against the live page before relying on it in a write-up. Quotes marked "(search snippet)" came from a search result summary, not from a fetched page.

Machine state for reference: Windows 11, RTX 4070, driver 610.88, HAGS OFF.

---

## Q1. Dynamic priority boost on a satisfied wait (same base priority preemption)

**Found: yes (mechanism), no (size or length of the boost).**

Quote A, Priority Boosts:
> "Each thread has a *dynamic priority*. This is the priority the scheduler uses to determine which thread to execute. Initially, a thread's dynamic priority is the same as its base priority. The system can boost and lower the dynamic priority, to ensure that it is responsive and that no threads are starved for processor time. The system does not boost the priority of threads with a base priority level between 16 and 31. Only threads with a base priority between 0 and 15 receive dynamic priority boosts."

Quote B, Priority Boosts:
> "When the wait conditions for a blocked thread are satisfied, the scheduler boosts the priority of the thread. For example, when a wait operation associated with disk or keyboard I/O finishes, the thread receives a priority boost."

Quote C, Priority Boosts:
> "After raising a thread's dynamic priority, the scheduler reduces that priority by one level each time the thread completes a time slice, until the thread drops back to its base priority. A thread's dynamic priority is never less than its base priority."

URL: https://learn.microsoft.com/en-us/windows/win32/procthread/priority-boosts

Verdict (Quote A and B): Supports the idea that a thread whose wait is satisfied gets a boost. THREAD_PRIORITY_NORMAL in NORMAL_PRIORITY_CLASS is base 8, which is inside the 0 to 15 range the page says can be boosted. The page's examples are I/O and keyboard. It does not name events, so an event set is covered only by the general rule.

Verdict (Quote C): Does not give the size of the boost or how long it lasts beyond "one level each time the thread completes a time slice." It does not state the time slice length.

Quote D, Scheduling Priorities:
> "If a higher-priority thread becomes available to run, the system ceases to execute the lower-priority thread (without allowing it to finish using its time slice) and assigns a full time slice to the higher-priority thread."

URL: https://learn.microsoft.com/en-us/windows/win32/procthread/scheduling-priorities

Verdict: Supports preemption of a running thread by a higher-priority ready thread. It does not say "same base priority." That case is covered by the boost rule (Quote B).

Quote E, Context Switches:
> "The most common reasons for a context switch are:
> - The quantum of a thread expired, and another thread with at least the same priority is ready
> - A thread with a higher priority has become ready to run.
> - A running thread needs to wait."

URL: https://learn.microsoft.com/en-us/windows/win32/procthread/context-switches

Verdict: Supports the idea that a context switch can happen when a higher-priority thread becomes ready. The page gives no quantum value.

Quantum length: not found on these three pages. The observed 5 to 60 ms wait is not explained by any quoted number.

---

## Q2. Which logical processor a ready thread lands on

**Found: partly. The SMT sibling, last-run-on, and idle-processor rules: not found.**

Quote F, Multiple Processors:
> "When you specify a *thread ideal processor*, the scheduler runs the thread on the specified processor when possible. Use the SetThreadIdealProcessor function to specify a preferred processor for a thread. This does not guarantee that the ideal processor will be chosen but provides a useful hint to the scheduler."

URL: https://learn.microsoft.com/en-us/windows/win32/procthread/multiple-processors

Quote G, Multiple Processors:
> "Scheduling is still determined by thread priority, but it can be influenced by setting thread affinity and thread ideal processor, as discussed in this topic."

URL: https://learn.microsoft.com/en-us/windows/win32/procthread/multiple-processors

Quote H, SetThreadIdealProcessor:
> "Sets a preferred processor for a thread. The system schedules threads on their preferred processors whenever possible."

URL: https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadidealprocessor

Verdict (F, H): Neutral to our observation. The docs say the ideal processor is a hint, not a guarantee. Landing on LP 14 when the ideal is LP 15 is allowed by this wording, but the docs do not explain why LP 14 was chosen.

Not found: any Microsoft Learn text on SMT siblings, last processor run on, or idle processor selection. I searched the Multiple Processors page and the SetThreadIdealProcessor page. The pages I fetched do not cover these.

---

## Q3. CPU-side GPU scheduling with HAGS OFF (one DMA buffer per node at a time?)

**Found: partly. The one-at-a-time-per-node claim: not found.**

Quote I, DirectX devblog, "Hardware Accelerated GPU Scheduling" (fetched extract):
> "They submitted to a global queue where it was executed in a strict "first to submit, first to execute" fashion."

URL: https://devblogs.microsoft.com/directx/hardware-accelerated-gpu-scheduling/

Verdict: Ambiguous. The surrounding text is about the older model (the post mentions "pre-WDDM days"). It does not clearly describe WDDM 2.x with HAGS OFF. Treat it as background only.

Quote J, same post:
> "We have always had a high-priority thread running on the CPU that coordinates, prioritizes, and schedules"

Verdict: Supports that, without HAGS, a CPU-side scheduler thread decides GPU work order. Note this is the scheduler's own thread, separate from our driver threads.

Quote K, same post:
> "With the right hardware and drivers, Windows can now offload most of GPU scheduling to a dedicated"

URL as above.

Verdict: Implies that without HAGS the scheduling stays on the CPU. Matches the HAGS OFF setup.

Quote L, same post:
> "This approach to scheduling the GPU has some fundamental limitations in terms of submission overhead"

Verdict: Supports that CPU-side scheduling has a submission cost. It does not give numbers.

Quote M, WDDM "Submitting a command buffer" and DXGKDDI_SUBMITCOMMANDTOHWQUEUE (search snippets):
> "The GPU scheduler calls the KMD's DxgkDdiSubmitCommand function to request that the driver queue the DMA buffer to the GPU execution unit. Each DMA buffer submitted to the GPU contains a fence identifier." (search snippet)

URL: https://learn.microsoft.com/windows-hardware/drivers/display/submitting-a-command-buffer

Verdict: Describes the queueing path. It does not say one buffer per node at a time, so it neither supports nor contradicts the claim.

Not found: any text that says work is handed over one DMA buffer or packet at a time per engine (node) and that later work waits for earlier work. The WDDM "node" and "engine" terms were not defined on any page I reached.

---

## Q4. GPU time slice or preemption quantum

**Found: granularity documented. A millisecond time slice or quantum: not found.**

Quote N, GPU Preemption:
> "If the OS can't successfully preempt long-running packets, then:
> - High-priority GPU work (such as work required by the Desktop Window Manager (DWM)) can be delayed. This delay results in glitches during window transitions and animations.
> - The TDR process might repeatedly reset the GPU, and eventually cause a system bug check to occur."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-preemption

Verdict: Shows that preemption is per packet and that long packets can be a problem. It does not give a time value.

Quote O, GPU Preemption:
> "Specify the supported level of preemption granularity in the D3DKMDT_PREEMPTION_CAPS structure, which takes constant values from the D3DKMDT_GRAPHICS_PREEMPTION_GRANULARITY and D3DKMDT_COMPUTE_PREEMPTION_GRANULARITY enumerations."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-preemption

Verdict: Documents that granularity is a driver-reported level, not a time. The enumeration names (DMA buffer, primitive, triangle, pixel, shader boundary) come from a search snippet of the enumeration page and were not fetched.

Quote P, GPU Preemption:
> "Request mid-DMA buffer preemption from the GPU when the Dxgkrnl scheduler sends a preemption command. Hardware devices that have a finer granularity of mid-DMA buffer preemption should produce a better customer experience."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-preemption

Verdict: Supports that preemption can happen inside a DMA buffer on capable hardware. It does not give a quantum.

Quote Q, GPU Preemption (on paging commands):
> "...the paging commands will be scheduled before any other commands on that engine."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-preemption

Verdict: Does not address the 21 to 36 ms wait. It is about paging buffers only.

Not found: a WDDM GPU time slice in milliseconds. The HAGS devblog mentions "quanta management" but gives no value. TdrDelay is a timeout before a GPU reset, not a scheduling slice, and no source I read says otherwise. DXGK_SCHEDULINGLOG: not found on Learn in my searches.

---

## Q5. Default interrupt target and DPC processor

**Found: policy values documented. The default target (LP 0): not found. DPC processor rule: not explicitly found.**

Quote R, Interrupt Affinity:
> "The affinity of an interrupt is the set of processors that can service the interrupt. Each device has an affinity policy. The operating system uses the affinity policy to compute the affinity for that device's interrupts."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/interrupt-affinity-and-priority

Verdict: Supports that the OS computes interrupt affinity from the policy. Does not say what the default is.

Quote S, Interrupt Affinity:
> "Microsoft recommends using the default policy if applicable."

URL: as above.

Verdict: Does not address LP 0. It says nothing about which processor the default picks.

Quote T, IRQ_DEVICE_POLICY:
> "IrqPolicyMachineDefault = 0" ... "The device does not require any particular assignment of interrupts to processors."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ne-wdm-_irq_device_policy

Verdict: Supports that the default policy does not pin interrupts. Does not say LP 0 is chosen.

Quote U, IRQ_DEVICE_POLICY:
> "On non-NUMA computers, the operating system can assign the interrupt to any processor."

URL: as above (for IrqPolicyOneCloseProcessor).

Verdict: Neutral. It says LP 0 is allowed but not that it is chosen by default.

Quote V, Introduction to DPC Objects:
> "Because ISRs must execute as quickly as possible, drivers must usually postpone the completion of servicing an interrupt until after the ISR returns. Therefore, the system provides support for deferred procedure calls (DPCs), which can be queued from ISRs and which are executed at a later time and at a lower IRQL than the ISR."

URL: https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/introduction-to-dpc-objects

Verdict: Supports that DPCs are queued from ISRs and run later at lower IRQL. It does not say which processor runs them.

Not found on Learn: a statement that a DPC runs on the processor that took the interrupt. An xperf page describes DPCs as "on a queue specific to each processor" (search snippet, not fetched). That suggests per-processor queues but does not state the rule for our case.

NVIDIA docs: searched once. No NVIDIA source on interrupt affinity or the DevicePolicy value was found. The NVIDIA release-note PDFs that came up cover versions and fixes only.

---

## Summary of findings

1. Q1 (priority boost): Found. The boost on satisfied waits is documented. Size and duration of the boost, and the quantum length: not found.
2. Q2 (processor choice): Partly found. The ideal processor is a hint, not a rule. SMT sibling and idle-processor selection: not found.
3. Q3 (GPU submission with HAGS OFF): Partly found. CPU-side scheduling and its overhead are documented. One-packet-per-node-at-a-time: not found.
4. Q4 (GPU time slice): Granularity documented, no time value. A WDDM time slice or quantum in ms: not found.
5. Q5 (interrupt target and DPC processor): Policy values documented. Default target LP 0: not found. DPC same-processor rule: not found on Learn. NVIDIA: not found.
