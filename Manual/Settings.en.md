# Settings

[日本語](Settings.md) | English

This page lists only the commonly used settings.

## Structure

Create one deformer asset per character. Add as many "swings" (skirt, hair, and so on) to it as you need.

When a vertex belongs to several swings, the one higher in the list takes priority.

## Create a swing from the model

1. In **Swings**, choose **Add → Select on Model**. Left-drag across the visible strands or parts. Each touched part selects its connected vertices within the same material. Click for one part or Shift-drag to add to the selection.
2. Cyan vertices are available. Orange vertices already belong to an enabled swing. Use **Select all of the same material** to include disconnected parts, or turn on **Exclude with brush** and drag to trim the part under the cursor.
3. Choose **Create from Selection** to add one card and open **Pin**. To take over the overlapping area, check **Give the new swing priority**. Press Esc or **Cancel** before creating to return to the previous view.

Partial selections use vertex indices from the displayed LOD. Choose whole material slots when simulating multiple LODs.

## Generate cloth swings from bone chains

1. In the swing list, choose **Add → Generate from Bone Chains...**. Accessory branches on the first simulated LOD are detected from the skin weights.
2. Choose how to group them: by region and connectivity, by parent and material, or by individual chain.
3. Use **Preview** to highlight a row, then edit its name and check the swings you want.
4. Choose **Create Swings**. The cloth cards are added after the existing ones.
5. Preview the motion and save.

By default, vertices claimed by enabled swings are excluded, and only branches with at least two bones and eight vertices are listed. Set Minimum chain bones to one to include single-bone accessories. Each new card starts with a skin-weight root pin and a per-piece distance fade scaled to its branch length. One undo removes the whole generation.

In Python and the MCP ChiffonTools, pick candidates from the result of `detect_bone_chain_candidates` and pass them to `generate_swings_from_bone_chains`. Detect again if the target range changes.

## Check the selected swing

Use **Highlight** above the preview. In Model view, the selected region has a bright rim and the rest of the mesh is dimmed. The region includes pinned vertices. Mask views keep their own colors.

- **Off** hides the highlight.
- **Temporary** highlights the region for 1.5 seconds, fading over the last 0.5 seconds. Click the same swing to show it again.
- **Always** follows the selected swing.

The editor starts in **Temporary** each time you open it.

## Grab cloth in the preview

1. In Model view, enable **With Cloth**. **Grab Cloth** is on by default.
2. Left-drag a movable part of the cloth. The surrounding cloth keeps simulating while you hold it.
3. While holding, scroll up to widen the grab or down to narrow it.
4. Release the mouse button to let go.

The default radius of 0 cm grabs a single point. You can also enter a value in **Radius (cm)**. A hint appears beside the cursor on your first grab in the project. The radius briefly appears there when you scroll.

## Preview wind

### Wind in the preview

1. In Model view with **With Cloth** enabled, turn on **Wind** beside the grab controls. Wind speed rises and falls over a few seconds around the selected speed, initially 3 m/s.
2. Click the rotation icon next to Wind. A wind arrow and a horizontal ring appear on the model. The notch on the ring marks the front of the mesh (+X), and the cyan arrow points downstream.
3. Left-drag anywhere in the preview to change the direction. Drag sideways to rotate horizontally, or up and down to tilt. Scroll to change strength. A longer arrow means stronger wind.
4. Release the drag or click the icon again to hide the guides. The wind keeps blowing.

**One gust** adds a one-second pulse, even when steady wind is off. Preview speed and direction last for the current editor session.

### Wind multipliers

| Setting | Default | Effect |
| --- | ---: | --- |
| Character → Overall Wind Multiplier | 1 | Scales every swing. Set it to 0 to stop wind while keeping each swing's setting |
| Motion → Wind Response | 1 for cloth, 0.2 for new soft bodies | Scales the selected swing |

The two values multiply together. Both are saved in the asset and also scale level wind.

### Stylized wind

New deformers have **Stylized Wind** enabled by default under **Character**. Existing deformers keep their previous setting. Try **Wind** or **One gust** in the preview. Waves travel from the roots of cloth and hair toward the tips and move downwind across a hem. Save the asset to use the same settings with level wind and Blueprint overrides. The preview breeze itself is temporary.

| Control | Default | How to tune it |
| --- | --- | --- |
| Wave Strength | 0.5 | Peak wave acceleration as a multiple of steady wind. Zero leaves only ordinary wind |
| Wave Frequency (Hz) | 1.0 | Cycles per second. Lower it for slower motion |
| Wavelength (cm) | 30 | Start near the root-to-tip length for an S curve. Try shorter wavelengths for short hair |

Start with a 3 m/s side wind. Tune wavelength first, then strength. Check pin masks and travel limits if movement is too small. Pieces without a fully pinned vertex use height in the reference pose to propagate the wave. Soft bodies keep ordinary wind.

### Level wind

1. Place a **Wind Directional Source** in the level. Chiffon samples wind at each mesh automatically.
2. Point the source arrow downstream and set **Speed**. A Speed of 3 gives 3 m/s.
3. Animate **Speed** to vary the wind over time.

UE blends sources by **Strength** and applies distance falloff within the radius of a point source.

### Override wind for one character

1. Call **Get Mesh Deformer Instance** on the skeletal mesh component and cast it to **ChiffonDeformerInstance**.
2. Pass a world-space velocity in m/s to **Set Wind Velocity**. A zero vector keeps that character in still air.
3. To return to level wind, call **Use Level Wind** on the same instance.

## Mask

The mask sets how freely each vertex moves, from 0 to 1.

- 0: pinned (follows the skin)
- 1: swings freely

Build it by stacking layers such as height, distance from bones, and hand painting.

## Motion (per swing)

| Setting | Default | Effect |
| --- | ---: | --- |
| Max Swing Distance | 50 cm | How far it may move from the skinned position |
| Stretch Stiffness | 1.0 | Higher values stretch less |
| Allowed Stretch | 0 | 0.05 allows up to 5% stretch |
| Bend Stiffness | 0 | Applies per card in both modes. 0 disables bending and 1 gives the strongest resistance to folding |
| Shape Stiffness | 0.6 | Higher values keep the original shape more |
| Skin Position Stiffness | 0 | Higher values follow the animation more closely |
| Damping | 0.2 | Higher values settle faster |
| Gravity | 0 | Use a negative Z to pull downward |
| Movement Inertia | 1.0 | How much it lags behind character movement. 0 = no lag |
| Reduction | On | Reduces the number of simulated vertices |
| Method | Collapse Edges | Choose Collapse Edges or Remesh |
| Simulation Reduction | 25 % | Target share of simulated vertices to remove |

For **Simulate** swings, **Collapse Edges** keeps every particle whose pin mask is strictly between 0 and 1. This lets neighboring vertices move independently through the transition from pinned to free. A wide transition can prevent the mesh from reaching the target reduction. Mask Difference Tolerance applies to Remesh and Soft Body and is hidden for Simulate with Collapse Edges.

The existing pin mask scales movement inertia, rotation inertia, steady wind and Stylized Wind. A value of 0 pins the particle, 0.5 halves the inertial shift, resisted angle and wind acceleration, and 1 gives full response. Gravity and damping stay unchanged.

## Skin collision mesh reduction

Open **Character → Body → Skin Reduction** on the left. This option defaults to off. At cook time each LOD simplifies unsimulated parts and the separate Body Mesh independently. All swings share the resulting surfaces. Render triangles and cloth particles stay unchanged.

- **Reduction (%)** targets the percentage of triangles removed. Start with 70%. Zero keeps the original faces. Open boundaries and narrow pieces can limit reduction. The preview reports remaining and original triangle counts.
- **Reduction Method** offers Collapse Edges and Remesh. Remesh also flips edges between retained vertices to improve triangle shape. Both methods keep the original skin weights. Same-mesh faces follow Use Morph Targets for Simulation. The separate Body Mesh follows bones only.
- **Show Skin Collision Mesh** draws the cooked unsimulated parts in cyan and the separate Body Mesh in orange. This preview switch is temporary. Lower the reduction percentage if cloth starts to penetrate the surface.

The preview also works with collision off. Enable **Allow Unsimulated Mesh Collision** for collision, and **Collide With Unsimulated Parts** on swings that should collide with the same mesh. Leave the latter off to use only the separate Body Mesh.

## Collision (per swing)

You can edit **Collide With Unsimulated Parts** while the solver has this collision disabled. If an enabled swing requests it while **Allow Unsimulated Mesh Collision** is off or **Mesh Contact Push-Out Iterations** is zero, a warning appears under the checkbox. Choose **Open Solver Settings** to locate the blocking field. This leaves all settings unchanged. Issues shows the total number of affected swings.

| Setting | Default | Effect |
| --- | ---: | --- |
| Collide With Physics Asset | On | Collides with capsules and spheres |
| Thickness | 0.5 cm | Gap kept from collision surfaces |
| Self Collision | On | Collides with itself. Standard mode only |
| Self Collision in Lightweight Mode | Off | Also collides with itself in Lightweight Mode |
| Collide With Groups | None | Receives contact from selected swings, including in GPU Lightweight Mode |

## Arms, chest and thick garments

Set the swing **Mode** to **Soft Body** to build thickness inward from the skin and jiggle it while preserving volume.

### Range and thickness

| Setting | Default | Effect |
| --- | ---: | --- |
| Limit to Region | Off | Only vertices inside an ellipsoid are used. Ctrl-click the skin in the selection view to place its center |
| Use Capsule Region | Off | Uses a capsule instead of an ellipsoid. Suited to arms |
| Soft Body Depth | 2 cm | Thickness taken inward from the skin |
| Backing Direction | 0 | Direction of the thickness. 0 follows the surface normal. For a wrinkled chest, point it toward the rib cage |

For an upper arm, select the skin material and upper-arm bone, and check the selection overlay to exclude the sleeve. **Create mirrored region** creates the region on the other side. **Show cooked volume in selection view** shows the shape of the thickness. Pin boundaries such as the shoulder and elbow to the bones with the pin mask.

### Motion

| Setting | Default | Effect |
| --- | ---: | --- |
| Soft Body Softness | 0.5 | 0 is firm like muscle, 1 is very soft |
| Volume Preservation | 0.9 | Higher keeps more volume when pressed |
| Soft Body Cohesion | 0.4 | Higher removes small surface ripples |

Enable the press sphere to push the surface by dragging in the model view.

### Contact with clothes

1. Under the garment's **Collide With Groups**, select the body's soft body. The body then pushes the garment.
2. To let the garment push back on the body, turn on **Two-way contact** below it.

A deformer with soft bodies runs in **GPU Normal** even when **CPU Async** is selected.

### Swing a whole region with a virtual jiggle bone

Swings the whole region with one virtual bone. The region lags as the character starts moving and settles after a stop. Vertices with a zero pin mask do not move.

| Setting | Default | Effect |
| --- | ---: | --- |
| Whole-Body Swing | Off | Swings the whole region |
| Swing Strength | 1 | Strength of the swing (0–1) |
| Swing Frequency | 2.5 Hz | Lower is slower and wider; higher follows sooner |
| Swing Damping | 0.2 | Higher shortens the oscillation after a stop |
| Swing Limit (cm) | 4 cm | Maximum swing distance |
| Deformation Feedback | 0 | How much of the pressed deformation feeds back into the swing |

If the surface folds during a sudden stop, lower **Swing Strength** or **Swing Limit (cm)**.

## Solver (whole character)

| Setting | Default | Effect |
| --- | ---: | --- |
| Lightweight Mode | On | Skips cloth CCD and edge contacts. Each card keeps its bend stiffness |
| Substeps | 2 | Higher values are more stable but cost more |
| Iterations | 2 | Higher values are stiffer but cost more |
| Teleport Distance | 100 cm | Resets the cloth when the character moves farther than this in one frame |
