# ADR 05 — RenderGraph: Resource Model, Declaration-Driven Sync, Explicit Present

## Context

View-scoped render targets were created with hard-coded usage unions guessed by the wrong layer; transients were realized per Compile with no cross-frame reuse; presentation was an implicit backend blit with no viewport control. Later, use-driven barrier tracking (emitting barriers lazily at binding time from reflection side effects) demonstrably missed declared hazards — SYNC-HAZARD-READ-AFTER-WRITE between culling and the indirect-draw consumers — and cannot in principle cover access channels that never appear as tracked bindings (BDA pulls, indirect-argument ranges). The graph already collected per-pass access declarations for ordering, then discarded them.

The resource layer beneath the graph had its own fragmentation: usage, lifetime, and memory domain were baked into class names (a type zoo), the usage axis existed in three vocabularies with translation tables between them, and a view concept existed without a name — smuggled through binding flags and sentinel values.

## Decision

### Frame model and transients

1. **Builder/singleton split.** The per-frame graph object is `RenderGraphBuilder` (UE `FRDGBuilder` analogue); a module-level `RenderGraph` singleton owns cross-frame facilities (PipelineRegistry, `RGTexturePool`, Tick/Shutdown).

2. **Renderer-driven transient targets, pooled.** Renderers create view targets on the builder each frame. Graph-created transient textures come from a cross-frame pool. This defines view-target ownership alongside the scene snapshot model in [ADR 06](06-scene-snapshot-and-view-owned-rt.md). Pool return is immediate (no GPU gate), safe by single-queue submission ordering and per-frame state initialization. The transient/persistent split criterion is whether content carries information across frames; persistent state is Imported.

3. **Imported backbuffer.** Passes write the stable texture returned by `GetBackBuffer()` through ordinary imported texture views. Within one graph, passes share one import to establish read/write ordering. Camera viewports supply the layout for presentation. Vulkan selects the acquired image during `BeginFrame()` and clips presentation blits to the acquired image's extent during recording.

### Synchronization

4. **Declaration-driven sync.** Every access a pass makes to a graph resource is declared as a view in its Parameter — *touch it ⇒ declare it*. The graph is the single source of truth for inter-pass synchronization; undeclared access is a pass-author bug surfaced by validation.

5. **Prologue transitions, destination-only.** At Compile, each surviving pass's declarations produce a prologue describing the resource states the pass needs. Each transition carries a view and a destination stage mask. The graph uses the view's declared `Stage` first, then the stage implied by its usage, then the pass's `DefaultStage`. Graphics and Transfer default to `AllGraphics` and `AllTransfer`, and Vulkan maps those groups directly to its native synchronization flags. See [RenderGraph pass standards](../standards/rendergraph.md) for authoring rules.

6. **Emission-side diff tracker.** The backend keeps a single-writer state cache: a prologue entry whose desired state differs materializes exactly one barrier. Tracker update sources are restricted to prologue transitions and backend-reserved sites (swapchain, uploads, host writes, AS builds). All passes record into one shared frame secondary so producer writes, prologue barriers, and consumer reads share one command-buffer context (sync validation does not resolve cross-secondary hazards).

### Resource and view model

7. **Two resource kinds plus acceleration structures.** RHI exposes `RHIBuffer`, `RHITexture`, and AS — usage, lifetime, and memory domain are no longer class names. Lifetime is chosen at the creation API (persistent / transient-arena / readback); usage unions live on the creation descriptor, mirroring `VkImageUsageFlags`/`VkBufferUsageFlags`.

8. **Value-semantic RHI views.** An RHI view carries a resource reference, role, access direction, and range. Bindings and attachments hold these views by value. Prologue transitions pair the RHI view with its synchronization stage. The backend resolves and caches native views.

### Declaration currency

9. **Views are the graph's declaration currency.** Pass Parameter fields declare usage, access, and optional stage in the RG view type. The wiring supplies the graph resource identity and can select a texture mip range. `AddPass` collects the declarations by value and binds each view to the builder's resource table. After Compile realizes the required resources, the pass resolves its RHI views by index on demand through `ResolvedView()`.

10. **Usage is declared at creation; views are checked against it.** Creation takes the RHI descriptors including a required usage union — what the resource may be used for is the creator's explicit call. Compile checks every surviving view's role against it and fails the frame on under-declaration.

11. **One Read/Write axis, RHI-level.** Access is `RHIAccess{Read, Write}` — Vulkan's sense — shared by graph declarations and sync states. Role is Usage's axis; transitions carry Usage so the backend maps (Usage, Access) to native access bits at emission. Flattened (role × read-write) product enums are rejected at every layer.

### Frame-start uploads

12. **Persistent-buffer creation is synchronous; uploads are decoupled and frame-start batched.** `CreateBuffer` is a pure allocation on the calling thread (thread-safe: VMA locks internally, `vkCreateBuffer` is device-level) and the ref is Ready at return — device addresses are bakable in the requesting frame's geometry table, and the Ready gate needs no special-casing. Buffer Descs never carry data: uploads go through `UploadBuffer(ref, bytes)` (any producer thread), which snapshots the bytes and enqueues a frame-affined task tagged with the producer's frame ordinal. The RHI thread drains the frame's tasks before Execute — staging allocation and host copy happen there — and the frame-start batch records one copy per entry plus one aggregated transfer-write → consumer-read barrier ahead of the BLAS batch, which reads geometry buffers. Frame affinity makes one producer frame's uploads land atomically; the atomic unit is the producer's frame, not the buffer. RenderResult carries no uploads — the packet stays reserved for work the renderer decides per frame (AS builds). Texture creation is also synchronous. Texture uploads use the frame-affined task queue and its frame-start image batch.

### Sync vocabulary reduction

13. **Transitions are view + stage; layout is derived, never declared.** Within the supported feature set every layout a pass can need is a pure function of the view's (Usage, Access) — a declared layout validated against that function would carry zero information, so the declaration axis was rejected together with the RHI-level layout enum and the per-kind state structs. The backend's native mapping owns the (Usage, Access) → {access mask, layout} table and translates the declared direction faithfully. Presentation has no layout vocabulary at any layer above the backend: the backend transitions the acquired image to the present layout after the final write.

14. **Prologue merge accumulates unions.** Several views of one resource (and, for textures, one subresource range) inside one pass merge into a single transition that accumulates the usage, access, and stage union by value; a mixed union (e.g. Sampled | Storage on one range) maps to the shared layout (General) in the backend table.

15. **Imported resources join the prologue.** Imported views produce transitions exactly like graph-created ones, and the usage check answers from the realized RHI object's creation usage instead of skipping the check. The backend tracker needs no change: it is device-level and persistent for images, and its correctness rests on the discipline that every resource state change — prologue or backend-reserved site — flows through it.

### Host-visible memory, readback, and AS lifetime

16. **All host-visible memory is contractually host-coherent.** Host writes are implicitly visible to later submissions, so no HOST-stage barrier or manual flush exists anywhere in the engine (the D3D12 UPLOAD-heap and Granite linear-allocator precedent). There is deliberately no non-coherent path: the "no barrier" claims of decision 12 and the transient belts' direct binding both rest on this invariant.

17. **Readback destinations are graph-invisible by design.** The readback destination ring is a backend-internal sync site, never a graph resource; the pass declares only the source's transfer-read and carries `NeverPrune`, since the graph-invisible write would otherwise let Compile prune the pass.

18. **TLAS is rebuilt per frame.** The renderer creates a fresh TLAS each frame sized to the instance count; there is no persistent TLAS backing and no refit/update path. Dynamic scenes repack instances every frame anyway, so persistence buys little and costs the whole update and capacity-management machinery.

### Compiled RHI pass graph

19. **Compile prepares backend-independent execution data.** Each surviving Pass records an owned command list after resource resolution. Every Pass declares its category with `RHIPassType`. At C++ compile time, `AddPass` checks that the command list and pipeline request match the declaration. The category determines `DefaultStage`. Each `RHIPassNode` holds its resolved prologue and any graphics attachments, Ready RHI pipeline, and owned shader bindings. Bindings apply across one node, so two nodes that share a pipeline can carry different resources and push constants. The backend resolves native resources and applies the bindings at execution time, after frame-start work.

20. **`RHIPassGraph` retains the surviving dependency graph and its execution order.** Nodes are stored in execution order and each node holds its graph-local predecessor indices. Compile picks the earliest-registered node whenever several nodes are topologically ready. `RenderResult` retains each view's graph in frame execution order. Vulkan visits each graph's nodes in the shared frame secondary described in decision 6, then draws the frame's ImGui overlay before presentation.

20. **Dynamic view collections.** A pass parameter may own a vector of views for resources whose count is known only at frame construction. Each element participates in dependency planning, usage validation, prologue generation, and resolution. AddPass takes ownership of the parameter and fixes the collection size and storage for compilation. Buffer views can select byte slices, so a draw can retain one indexed-indirect slot in its command packet. Vertex and index uses infer the VertexInput synchronization stage.

## Considered alternatives

- **Camera-owned targets with renderer-declared specs** — rejected: simulates usage decisions by hand without graph knowledge.
- **Usage union guessed at creation by a central loader** — rejected: couples one layer to every renderer's needs and over-allocates.
- **Pool inside the RHI backend** — rejected: the backend cannot know when a resource is idle; lifecycle leaks graph concerns into RHI.
- **Use-driven barrier tracking** — rejected: cannot cover every access channel and demonstrably missed declared hazards.
- **Graph-explicit Before/After with a stateless backend** — rejected: non-graph writes converge in the backend, so the graph cannot always name a correct Before; the state machine must live where all writes converge.
- **Canonical frame-end state contract** — rejected: unnecessary once the backend tracker holds cross-frame state.
- **Immediate-context submission per buffer** — rejected for persistent buffers: N meshes cost N staging allocations and N scattered submissions, and the profiler smears upload work across the timeline instead of one labeled frame-start batch.
- **Persistent TLAS with refit/update** — rejected: instances repack every frame in a dynamic scene, so a persistent TLAS adds capacity management, compaction, and update-flag machinery without saving the rebuild it exists to avoid.
- **Non-coherent host-visible memory with explicit flush** — rejected: one memory discipline everywhere (HOST_COHERENT) removes an entire barrier and flush class from the engine; the platform variance it would accommodate is not one we target.
- **Per-buffer upload lock, latest-data-only** — rejected: cross-buffer skew within one producer frame (some buffers land frame N's data, others N-1's).
- **Per-buffer upload queue with atomic counters** — rejected: preserves per-buffer order but not per-frame atomicity; pushes of two buffers for one frame can straddle the consumer's drain. The atomic unit is the producer's frame, which the frame-affined task queue already models.
- **RenderResult-carried upload list** — duplicates the frame-affined task transport and adds renderer plumbing.
- **Queued native creation (creation task on ThreadQueue::RHI)** — rejected for persistent buffers: creation is thread-safe (VMA internal locks, device-level vkCreateBuffer), and synchronous creation makes Ready immediate so the requesting frame's geometry table bakes real device addresses.
- **Fully deferred buffer creation (allocation at frame start)** — rejected: creation bakes device addresses on the caller thread, so the allocation must complete before the ref goes Ready.
- **Flattened usage/access enums** — rejected: they bake one axis into another's values; the type zoo and the product enums were the visible warts.
- **Passes constructing execution views standalone** — rejected: transients have no identity before Compile (pooling and pruning pay off exactly there), and views the graph never sees cannot feed declaration-driven sync.
- **Declared image layout on views** — rejected: every layout in the supported feature set is a pure function of the view's (Usage, Access), so a declared layout validated against that function carries zero information; the derivation lives in the backend's native mapping (decision 13).
- **RHI-level present layout** — rejected: presentation is the swapchain's private concern; the backend performs the move to the present layout natively and no graph node ever names it.
- **Storage-write access widening** — rejected: the declared direction translates faithfully, matching the attachment loadOp rule — a read-modify-writing shader declares `Read | Write`. Depth/stencil attachment coverage stays always-Read|Write as mechanism-inherent load/store semantics, not a guess about shader behavior.
- **Reflection-derived stage precision at Compile** — rejected: stage planning needs to cover every declared access, including indirect and device-address accesses that shader reflection cannot describe.

## Consequences

- The graph is the single truth for what each pass touches; the mapping table is the single place where sync precision lives; the backend needs no sync intelligence beyond native-barrier mapping and the two-source tracker discipline.
- One vocabulary end to end: RHI usage bits for roles (creation, views, sync planning), `RHIAccess` for direction, views carrying both from declaration through execution.
