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

In the swing list, choose **Add → Generate from Bone Chains...**. The dialog detects weighted accessory branches on the first simulated LOD. The default excludes vertices claimed by enabled swings and requires at least two bones and eight vertices per branch. Set Minimum chain bones to one to include single-bone accessories.

Group by region and connectivity, parent and material, or individual chain. Use **Preview** to highlight a row, edit its name and check the swings you want. **Create Swings** appends the selected cloth cards and rebuilds all simulated LODs in one undo step. Each card starts with a skin-weight root pin and a per-piece distance fade scaled to its branch length. Preview its motion before saving.

## Grab cloth in the preview

**Grab Cloth** is on by default. In the **With Cloth** preview, left-drag a movable part of the cloth. The surrounding cloth continues to simulate while you hold it. Release the mouse button to let go.

While holding the cloth, scroll up to widen the grab or down to narrow it. The default radius of 0 cm grabs a single point. You can also enter a value in **Radius (cm)**. A hint appears beside the cursor on your first grab in the project. The radius briefly appears there when you scroll.

## Preview wind

In Model view with With Cloth enabled, turn on **Wind** beside the grab controls. Wind speed rises and falls over a few seconds around the selected speed, initially 3 m/s. Click the rotation icon next to Wind to adjust it. A notch on the horizontal ring marks the front of the mesh (+X), and the cyan arrow points downstream. Left-drag anywhere in the preview to rotate horizontally or tilt up and down. Scroll to change strength. A longer arrow means stronger wind. Release the drag or click the icon again to hide the guides and keep the wind blowing. **One gust** adds a one-second pulse, even when steady wind is off.

**Character → Overall Wind Multiplier** scales every swing. **Motion → Wind Response** scales the selected swing. The overall multiplier defaults to 1. Wind Response starts at 0.2 for new soft bodies and 1 for cloth. The two values multiply together. Set the overall multiplier to 0 to suppress wind while keeping individual responses. Both multipliers are saved in the asset. Preview speed and direction last for the current editor session.

Place a **Wind Directional Source** in the level. Chiffon automatically samples wind at each mesh. Orient the source arrow downstream and set **Speed** (3 gives 3 m/s). UE blends sources by **Strength** and applies distance falloff within the radius of a point source. Animate **Speed** to vary level wind over time. The overall and per-swing multipliers scale this wind as well.

To override wind for one character, call **Get Mesh Deformer Instance** on the skeletal mesh component, cast to **ChiffonDeformerInstance**, and pass a world-space velocity in m/s to **Set Wind Velocity**. A zero vector keeps that instance in still air. Call **Use Level Wind** on the same instance to resume automatic wind.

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
| Bend Stiffness | 1.0 | Higher values fold less. Standard mode only |
| Shape Stiffness | 0.6 | Higher values keep the original shape more |
| Skin Position Stiffness | 0 | Higher values follow the animation more closely |
| Damping | 0.2 | Higher values settle faster |
| Gravity | 0 | Use a negative Z to pull downward |
| Movement Inertia | 1.0 | How much it lags behind character movement. 0 = no lag |
| Reduction | On | Reduces the number of simulated vertices |
| Method | Collapse Edges | Choose Collapse Edges or Remesh |
| Simulation Reduction | 25 % | Target share of simulated vertices to remove |

## Collision (per swing)

| Setting | Default | Effect |
| --- | ---: | --- |
| Collide With Physics Asset | On | Collides with capsules and spheres |
| Thickness | 0.5 cm | Gap kept from collision surfaces |
| Self Collision | On | Collides with itself. Standard mode only |
| Self Collision in Lightweight Mode | Off | Also collides with itself in Lightweight Mode |
| Collide With Groups | None | Receives contact from selected swings, including in GPU Lightweight Mode |

## Arms, chest and thick garments

1. Set the swing mode to **Soft Body**. For an upper arm, select the skin material and upper-arm bone. Use **Use Capsule Region** to fit a radius and axis along the limb. Check the selection overlay to exclude the sleeve.
2. For a chest without dedicated bones, Ctrl-click the skin in the selection view to place an ellipsoid. Adjust its radii, then use **Create mirrored region** with the model's left/right axis to create the other side. Edit bone filters and pin masks independently.
3. **Soft Body Depth** sets the inward thickness in centimetres. The cooker shortens columns where curvature requires it. For folded chest surfaces, set **Backing Direction** toward the rib cage. Inspect the result with **Show cooked volume in selection view**. Pin boundaries such as the shoulder and elbow. A skirt uses the same inward layers along the selected fabric.
4. Adjust **Soft Body Softness**, **Volume Preservation** and damping. Enable the press sphere, drag in model view, resize it with the mouse wheel and release to check recovery.
5. To have the body push a shirt, select the body as a collision partner on the shirt. Enable **Two-way contact** for arm/chest interaction or to let a taut shirt push back on skin. Selecting **CPU Async** on a deformer with active soft bodies runs the simulation in **GPU Normal**.

### Swing a whole region with a virtual jiggle bone

Enable **Whole-Body Swing** in the **Motion** tab of a **Soft Body** card. One spring per card follows the center of its movable vertices. The region lags as the character accelerates and settles after a stop. Vertices with a zero pin mask stay on the skin. More freely moving vertices receive more of the shared offset.

| Setting | Default | Adjustment |
| --- | ---: | --- |
| Whole-Body Swing | Off | Adds motion to the whole card. Use separate cards for independent left and right motion |
| Swing Strength | 1 | Fraction of the shared offset to apply (0–1). A change from 0 to 1 takes about 0.25 seconds |
| Swing Frequency | 2.5 Hz | Lower values produce slower, wider swings. Higher values follow the pose sooner (0.2–10 Hz) |
| Swing Damping | 0.2 | Damping ratio of the virtual spring (0–1). Raise it to reduce oscillation after a stop |
| Swing Limit (cm) | 4 cm | Maximum virtual spring displacement. The visible surface also receives local soft body deformation |
| Deformation Feedback | 0 | Fraction of the average deformation fed back into the spring (0–1). At 0, character motion drives the spring |

Include disconnected surfaces in one card to give both the same translation. Their seam can still open as the surfaces deform locally. For a dressed character, check the garment’s **Follow** setup. Compare the same jog and stop with the switch on and off, watching the skin, garment, pinned edge and settling motion. If the surface folds during a sudden stop, reduce **Swing Strength** or **Swing Limit (cm)** and repeat the same motion.

## Solver (whole character)

| Setting | Default | Effect |
| --- | ---: | --- |
| Lightweight Mode | On | Skips bend constraints and some collisions to reduce cost |
| Substeps | 2 | Higher values are more stable but cost more |
| Iterations | 2 | Higher values are stiffer but cost more |
| Teleport Distance | 100 cm | Resets the cloth when the character moves farther than this in one frame |
