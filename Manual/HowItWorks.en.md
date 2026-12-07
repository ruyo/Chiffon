# How it works

[日本語](HowItWorks.md) | English

Chiffon runs as a Mesh Deformer and computes cloth vertices with compute shaders. The solver is based on XPBD.

## Preprocessing

The editor does this automatically.

1. Merge vertices that are split at UV seams and similar places
2. Reduce the number of simulated vertices by collapsing edges or remeshing
3. Build the constraints that connect vertices

The rendered mesh keeps all of its vertices. Vertices that are not simulated follow the simulated cloth.

### Reduction methods

You can choose one for each swing.

- **Collapse Edges (default):** removes vertices by collapsing edges
- **Remesh:** after collapsing edges, rebuilds the parts that benefit as an even, coarser mesh. It can reach lower vertex counts

## Every frame

1. **Skinning:** find the target positions of the cloth
2. **Integration:** move the cloth with inertia, gravity and damping
3. **Constraints:** enforce stretch, bending, shape and the maximum swing distance
4. **Collision:** push the cloth out of the Physics Asset and other cloth
5. **Output:** apply the result to the render vertices and update normals

Steps 2 to 4 target 60 Hz and repeat according to the substep and iteration counts. Steps 3 and 4 alternate.

## Lightweight Mode

Enabled by default. GPU Lightweight Mode skips cloth bend constraints, continuous collision detection (CCD) and edge-to-edge contacts. Configured body surfaces, spheres, capsules and other swings still participate in contact. Enable **Self Collision in Lightweight Mode** on a swing to include self contact. One-way and two-way soft body contacts are available.

Set **Solver Mode** to **CPU Async** on the deformer to run Lightweight Mode on the CPU. With 1,024 or more particles, workers share particle updates and distance constraints with disjoint endpoints. Small cloths run on one worker. To compare both paths, play the same animation and watch **CPU solver** in the performance view while switching between `chiffon.CpuParallel 0` (serial) and `chiffon.CpuParallel 1` (allow parallel work, default).

## When it runs

With the default GPU Auto mode, cloth is simulated after the bones are finalized and before the cloth is drawn. When possible, it uses Async Compute to run alongside other rendering work.

When it cannot run early, it runs at the end of the frame (GPU Normal). This also applies when morph targets are included in the simulation.
