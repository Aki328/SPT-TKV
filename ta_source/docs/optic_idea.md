Using the optic camera can give you the right zoom while the overlay still slides around when walking, leaning or shooting. The camera matrix tells you where something appears inside the optic's picture, but not where that picture is displayed on the moving scope. This write-up explains the extra information I use to reproduce that placement. It assumes you already have basic memory reading and world-to-screen working.

Your browser doesn't support HTML5 video.

The idea

The optic camera renders its view into a texture: an image the game can draw onto another object. The scope lens is a mesh displaying that image, and the main camera sees the lens as part of the weapon. There are therefore two projections to account for. First, find where a world point appears in the optic image. Then find where the lens displays that part of the image on your screen. You do not need to read the texture's pixels or render the game scene yourself.

Code:

    World point -> optic image -> lens surface -> main camera -> screen

The pseudocode uses column vectors: clip = projection * view * position. In an object-to-world matrix, columns 0, 1 and 2 are the local X, Y and Z axes; column 3 is translation. readPtr reads an eight-byte pointer, readU32 reads an unsigned four-byte integer, and readVec3/readVec4 read three/four float32 values. Reads are little-endian and must return all requested bytes; a failed read aborts the sample rather than producing a zero value. U means the loaded UnityPlayer.dll base address. Ordinary vector operations, quaternion rotation and matrix multiplication can come from a math library.

1. Get the active optic and both cameras

You need the main and optic cameras' current view-projection matrices. The EFT.CameraControl.CameraManager singleton is the first pointer in that class's static_fields storage. Follow its Camera and OpticCameraManager references; the latter provides Camera and CurrentOpticSight. These properties have managed backing fields such as <CurrentOpticSight>k__BackingField. Follow CurrentOpticSight to select the correct sight, rather than taking the first entry in the weapon's optics list. A managed Unity object's native pointer is read at object + 0x10; this applies to the two cameras and LensRenderer below.

Code:

    CameraManager singleton
      -> Camera -> native main camera
      -> OpticCameraManager
           -> Camera -> native optic camera
           -> CurrentOpticSight -> active OpticSight

The view describes the camera's position and orientation; the projection describes its perspective, including field of view. I read the native camera's world-to-camera matrix at +0xA8, active projection at +0xE8, non-jittered projection flag at +0x57C and non-jittered projection at +0x780. Each matrix is 16 float32 values in column-major order. Use the non-jittered projection when the flag is nonzero, otherwise the active projection, then form VP = projection * view. This avoids using the TAA-jittered culling matrix at +0x128.

Code:

    func cameraMatrices(native):
        // Schedule these reads together, not as four separate round trips.
        view = readMat4(native + 0xA8)
        activeProjection = readMat4(native + 0xE8)
        nonJitteredSet = readU8(native + 0x57C)
        nonJitteredProjection = readMat4(native + 0x780)
        projection = nonJitteredProjection if nonJitteredSet else activeProjection
        return view, projection * view

Project the world point with the optic VP, then divide clip X and Y by W. The result is NDC: image-relative coordinates with (0, 0) at the center and edges at -1 and +1. These are not screen pixels yet. The main VP is used later to project the moving lens. Magnification already comes from the optic projection, so changing from 1x to 5x does not require another multiplication by five.

Read both cameras alongside the lens pose and material values. A fresh batch reduces timing differences but is not an atomic game-frame snapshot. Validate that the selected objects and camera poses agree, and briefly retry inconsistent samples. Smoothing a mismatched pair of matrices does not make it correct, and an old mapping must not survive a zoom or optic change. Section 6 explains the pose check; section 7 puts the reads together.

2. Find the lens, not the whole scope model

Follow the active OpticSight's LensRenderer. This identifies the renderer drawing the lens image, rather than the scope body, reticle or an arbitrary weapon mesh. A renderer determines what is drawn and which material it uses; its GameObject also provides the Transform and, for the supported mesh-renderer route, a MeshFilter containing the geometry reference. These three pieces have different jobs:

Code:

    OpticSight.LensRenderer
      -> GameObject -> MeshFilter -> Mesh: lens geometry and UVs
      -> GameObject -> Transform: lens position, rotation and scale
      -> Material -> Shader: how the lens image is drawn

From the native renderer, read its GameObject at +0x58. The GameObject has a component-array pointer at +0x58 and an eight-byte component count at +0x68. Each 16-byte entry contains a four-byte type ID at +0 and a native component pointer at +8. Find the Transform and MeshFilter using their runtime type ranges, rather than assuming an entry order. From the native MeshFilter, read the four-byte mesh instance ID at +0x60. The renderer's material-ID array pointer is at +0x170 and its four-byte material count at +0x180.

Mesh, material and shader references here are instance IDs, not pointers. The following lookup turns them into native addresses. I cache the resulting mesh/material route, not the entire Unity object table. All hash arithmetic uses wrapping unsigned 32-bit integers, while addresses use 64-bit integers.


Code:

    func component(gameObject, descriptor, limit = 64):
        entries = readPtr(gameObject + 0x58)
        count = readU64(gameObject + 0x68)
        require 0 < count <= limit
        firstType = readU32(descriptor + 0x30)
        typeCount = readU32(descriptor + 0x34)
        require 0 < typeCount <= 1024
        for i in range(count):
            entry = entries + i * 16
            if u32(readU32(entry) - firstType) < typeCount:
                return readPtr(entry + 8)
        fail("component missing")
     
    func instanceHash(id):
        x = u32(id * 0x1001 + 0x7ED55D16)
        x = u32(x ^ (x >> 19) ^ 0xC761C23C)
        x = u32(x * 0x21 + 0x165667B1)
        x = u32((x + 0xD3A2646C) ^ (x << 9))
        x = u32(x * 9 + 0xFD7046C5)
        return u32(x ^ (x >> 16) ^ 0xB55A4F09)
     
    func instance(id):
        require id != 0
        root = readPtr(U + 0x1A237F8)
        table = readPtr(root)
        mask = readU32(root + 8)
        require 8 <= mask <= (1 << 27) and (mask & 7) == 0
        require ((mask / 8) & (mask / 8 + 1)) == 0
        hash = instanceHash(u32(id))
        index = hash & mask
        for step in range(8, 513, 8):
            entry = table + index * 3
            storedHash = readU32(entry)
            if storedHash == (hash & 0xFFFFFFFC) and readU32(entry + 8) == u32(id):
                return readPtr(entry + 16)
            if storedHash == 0xFFFFFFFF:
                break
            index = (index + step) & mask
        fail("instance missing")
     
    // lensManaged comes from OpticSight.LensRenderer.
    lens = readPtr(lensManaged + 0x10)
    require readPtr(lens) == U + 0x17B0FC8  // MeshRenderer
    require readPtr(lens + 0x60) == U + 0x17B1100  // material-array subobject
    gameObject = readPtr(lens + 0x58)
    transform = component(gameObject, U + 0x19CEBC0)
    meshFilter = component(gameObject, U + 0x19CD980)
    require readPtr(transform + 0x58) == gameObject
    require readPtr(meshFilter + 0x58) == gameObject
    mesh = instance(readU32(meshFilter + 0x60))
     
    require readU32(lens + 0x180) == 1
    materialIDs = readPtr(lens + 0x170)
    material = instance(readU32(materialIDs))



The mask in that table is (capacity - 1) * 8, which explains index * 3 for a 24-byte entry. It is not an ordinary array indexed by instance ID. The route above handles one lens material and one submesh; I also reject a nonzero static-batch submesh count at renderer +0x122 (uint16) or extra vertex-stream ID at +0x25C (uint32), because those need additional geometry handling.

From the mesh, read local vertex positions, UV0 coordinates and triangle indices. UVs associate locations on a surface with locations in a texture. Decode the vertex channel formats, offsets and strides; do not assume positions and UVs are packed together. The following layout gives the addresses and sizes needed to do that. Positions use channel 0 and UV0 uses channel 4. Cache this static mesh data after validating it. The mesh itself does not need de-jittering.


Code:

    data = readPtr(mesh + 0x60)
    vertexCount = readU32(data + 0x78)
    require 3 <= vertexCount <= 4096
    require readU64(data + 0xE0) == 1  // one submesh
     
    func readChannel(data, vertexCount, channel, wantedDimension):
        descriptor = readBytes(data + 8 + channel * 4, 4)
        stream = descriptor[0]
        offset = descriptor[1]
        format = descriptor[2]
        dimension = descriptor[3] & 15
        require stream <= 3 and format == 0  // float32
        require dimension == wantedDimension
     
        streamInfo = data + 0x40 + stream * 12
        channelMask = readU32(streamInfo)
        streamOffset = readU32(streamInfo + 4)
        stride = readU8(streamInfo + 8)
        require (channelMask & (1 << channel)) != 0
        require stride >= offset + dimension * 4
     
        start = readPtr(data + 0xA0) + streamOffset
        buffer = readBytes(start, vertexCount * stride)
        values = []
        for i in range(vertexCount):
            // Decode dimension float32 values from this local byte buffer.
            values.append(floatVectorAt(buffer, i * stride + offset, dimension))
        require allFinite(values)
        return values
     
    positions = readChannel(data, vertexCount, 0, 3)
    uvs = readChannel(data, vertexCount, 4, 2)
     
    submesh = readPtr(data + 0xD0)
    firstByte = readU32(submesh + 0x20)
    indexCount = readU32(submesh + 0x24)
    topology = readU32(submesh + 0x28)
    baseVertex = readU32(submesh + 0x2C)
    indexFormat = readU32(data + 0xC8)
    require topology == 0 and indexFormat in [0, 1]
    require 0 < indexCount <= 24576 and indexCount % 3 == 0
    indexSize = 2 if indexFormat == 0 else 4
    require firstByte + indexCount * indexSize <= readU64(data + 0xB8)
    buffer = readBytes(readPtr(data + 0xA8) + firstByte, indexCount * indexSize)
     
    indices = []
    for i in range(indexCount):
        // Decode a uint16 or uint32 from the local buffer, then add baseVertex.
        index = unsignedIntegerAt(buffer, i * indexSize, indexSize) + baseVertex
        require index < vertexCount
        indices.append(index)
    // Every consecutive group of three indices is one triangle.



firstByte is already a byte offset, not an index to multiply by indexSize. floatVectorAt and unsignedIntegerAt above only decode the bytes already read; they do not perform more memory reads. Reuse a stream buffer if both channels share it.

3. What CW FX/OpticSight actually is

CW FX/OpticSight is the exact Unity shader name used by the lens-image rendering path I reproduced. A shader is a program the game runs on the GPU to position vertices and calculate the pixels it draws. A material selects that shader and supplies its settings, such as textures, scales and offsets. Think of the mesh as the surface, the shader as the drawing instructions, and the material as the current inputs to those instructions. This method reproduces its image-placement math; it does not install or inject a shader.

To identify it at runtime, inspect LensRenderer's material slots and resolve the material used for the lens image. Follow that material's shader instance ID at +0x60 through the same instance lookup. The Shader's parsed-data pointer is at +0x3D0; its name is a native string at parsedData +0x80. If that name is empty or the parsed pointer is null, read the Shader's own name at +0x78. This is a native byte string, not a managed UTF-16 System.String.


Code:

    func shaderString(address):
        if readU8(address + 0x20) == 1:
            length = 24 - readI8(address + 0x18)
            require 0 <= length <= 24
            bytes = readBytes(address, length)
        else:
            length = readU64(address + 0x10)
            require length <= 128
            bytes = readBytes(readPtr(address), length) if length else []
        require every byte is printable ASCII
        return string(bytes)
     
    shader = instance(readU32(material + 0x60))
    require readPtr(shader) == U + 0x1743CD0
    parsed = readPtr(shader + 0x3D0)
    name = shaderString(parsed + 0x80) if parsed else ""
    if name == "":
        name = shaderString(shader + 0x78)
    require name == "CW FX/OpticSight"



My current route expects a single lens material; if a renderer has several, the material/submesh association needs resolving instead of blindly choosing slot zero. Check for the name "CW FX/OpticSight" before using the formulas below. Finding properties with familiar names is not enough to identify a shader, and a different shader may place or distort the image differently.

4. Read the material's live settings

The shader explains the operations, but the equipped lens's live material supplies the values. Its runtime property sheet associates property IDs with descriptors and stored values. A property ID identifies a name; it is not an offset into the material. Resolve each ID through Unity's property-name registry, find the entries below, and use their descriptors to locate the corresponding four-float vectors.

Code:

    _CamTex          = the optic image texture sampled by this pass
    _Scales.x        = scale applied to lens-local positions
    _Shifts.x        = amount of lens-local displacement
    _ShiftDirection  = vector whose XYZ components define that displacement

The vector-sheet address is readPtr(material + 0x108) + 0x60. It contains separate arrays for IDs, descriptors and value storage. Property IDs use their top two bits to select a name table and their lower 30 bits as the index. This lookup is separate from the object-instance lookup in section 2.


Code:

    func propertyName(id):
        tag = id >> 30
        index = id & 0x3FFFFFFF
        if tag == 0:
            root = readPtr(U + 0x1A8E910)
            require index < readU32(root + 0x10) and index <= (1 << 20)
            slot = readPtr(root) + index * 8
        else:
            tables = {1: 0x19FE2C0, 2: 0x19FE6A0, 3: 0x19FE750}
            lastIndex = {1: 122, 2: 20, 3: 25}
            require index <= lastIndex[tag]
            slot = U + tables[tag] + index * 8
        // Read printable ASCII until NUL, with a 128-byte maximum.
        return readCString(readPtr(slot), 128)
     
    func materialVectorAddresses(material):
        sheet = readPtr(material + 0x108) + 0x60
        ids = readPtr(sheet + 0x10)
        descriptors = readPtr(sheet + 0x30)
        values = readPtr(sheet + 0x50)
        begin = readU64(sheet + 0x80)
        end = readU64(sheet + 0x88)
        bias = readI32(sheet + 0xC0)
        require begin <= end <= 256
     
        addresses = {}
        for i in range(begin, end):
            name = propertyName(readU32(ids + i * 4))
            if name not in ["_Scales", "_Shifts", "_ShiftDirection"]:
                continue
            descriptor = readU64(descriptors + i * 8)
            require (descriptor & (1 << 40)) == 0  // no color conversion
            offset = bias + (descriptor & 0xFFFFF)
            require 0 <= offset <= (1 << 20)
            addresses[name] = values + offset
        require len(addresses) == 3
        return addresses
     
    // Live sample: read all three float4 values alongside the cameras and TRS.
    scales = readVec4(addresses["_Scales"])
    shifts = readVec4(addresses["_Shifts"])
    shiftDirection = readVec4(addresses["_ShiftDirection"])
    require allFinite(scales, shifts, shiftDirection)



For this mapping, read _Scales, _Shifts and _ShiftDirection as live vectors; _CamTex explains the image source but its pixel data is not needed. The asset's saved defaults cannot replace these runtime values. Once resolved, cache the vector addresses and refresh their contents with the camera/lens sample. Re-resolve them when the material or its storage changes. Preserve legitimate changes instead of averaging them away. _Scales.x is separate from the weapon's FOV scale and is not simply the scope's advertised magnification.

5. Reproduce the image pass

The inspected CW FX/OpticSight image pass samples _CamTex with the following UV transformation. Texture UVs run from 0 to 1, so solving the expression at those two endpoints shows that the full optic image occupies mesh UVs 0.45 through 0.55, not the mesh's entire 0-to-1 UV range.

Code:

    textureUV = meshUV * 10 - 4.5

With my matrix/texture orientation, converting optic NDC to texture UV and inverting that shader operation gives the following. These constants come from the image pass, not from the scope's zoom level. Keep this orientation consistent with the matrices; the screen-space Y flip happens at the final screen conversion, not here.

Code:

    textureUV = opticNDC * 0.5 + 0.5
    meshUV = (textureUV + 4.5) / 10
    // Equivalent: meshUV = opticNDC * 0.05 + 0.5

Find the mesh triangle containing that UV. Calculate its interpolation weights in UV space, then apply those same weights to its three local vertex positions. That gives the lens-local point where the optic image belongs. For example, a point at the optic image's center maps to mesh UV (0.5, 0.5), which does not necessarily mean local position (0, 0, 0). The geometry determines that position.

Code:

    func cross2(a, b):
        return a.x * b.y - a.y * b.x
     
    // a,b,c are UVs; A,B,C are the corresponding local vertex positions.
    func pointOnTriangle(uv, a, b, c, A, B, C):
        d = cross2(b - a, c - a)
        if abs(d) < 1e-12:
            return none
        wb = cross2(uv - a, c - a) / d
        wc = cross2(b - a, uv - a) / d
        wa = 1 - wb - wc
        if min(wa, wb, wc) < -1e-7:
            return none
        return wa * A + wb * B + wc * C

That triangle interpolation explains the mapping, but I do not search the mesh for every point every frame. I compile the sampled region into a cached affine map: a center position plus two vectors describing how local position changes with U and V. Calculate the following from a non-degenerate triangle intersecting the sampled UV square:

Code:

    duvB = b - a
    duvC = c - a
    d = cross2(duvB, duvC)
    require abs(d) >= 1e-12
    Uaxis = ((B - A) * duvC.y - (C - A) * duvB.y) / d
    Vaxis = ((C - A) * duvB.x - (B - A) * duvC.x) / d
    center = A + Uaxis * (0.5 - a.x) + Vaxis * (0.5 - a.y)
     
    func localFromUV(uv):
        return center + Uaxis * (uv.x - 0.5) + Vaxis * (uv.y - 0.5)

Do not accept the first triangle's map without checking the others. Clip each UV triangle to the square [0.45, 0.55] on both axes, ignoring zero-area pieces. At each clipped vertex, compare that triangle's interpolated local position with localFromUV; I require agreement within 0.0000001 meters. Reject positive-area overlaps between clipped pieces and require their total area to equal 0.01 within 0.00000001. Shared edges are fine. Also reject a zero-area local surface. These checks establish that one affine map covers the entire image without gaps or conflicting surfaces; triangles outside the sampled region are irrelevant. The clipping helper below is also useful for the screen boundary later.


Code:

    // Polygons must be counterclockwise in the coordinate system being used.
    func signedArea(poly):
        return sum(cross2(poly[i], poly[(i + 1) % len(poly)])
                   for i in range(len(poly))) * 0.5
     
    func counterclockwise(poly):
        return reverse(poly) if signedArea(poly) < 0 else poly
     
    func clipPolygon(subject, boundary):
        output = subject
        for each edge (a, b) of boundary:
            input = output
            output = []
            if len(input) == 0:
                break
            previous = input[-1]
            for current in input:
                dp = cross2(b - a, previous - a)
                dc = cross2(b - a, current - a)
                if (dp >= 0) != (dc >= 0):
                    t = dp / (dp - dc)
                    output.append(previous + t * (current - previous))
                if dc >= 0:
                    output.append(current)
                previous = current
        return output
     
    imageSquare = [(0.45, 0.45), (0.55, 0.45), (0.55, 0.55), (0.45, 0.55)]
    pieces = []
    for each UV triangle (a,b,c) with local positions (A,B,C):
        piece = clipPolygon(counterclockwise([a,b,c]), imageSquare)
        if len(piece) < 3 or abs(signedArea(piece)) <= 1e-12:
            continue
        require len(pieces) < 256
        for uv in piece:
            // Use this triangle's barycentric formula above for the comparison.
            require distance(pointOnTriangle(uv, a,b,c, A,B,C), localFromUV(uv)) <= 1e-7
        for previous in pieces:
            overlap = clipPolygon(piece, previous)
            require len(overlap) < 3 or abs(signedArea(overlap)) <= 1e-10
        pieces.append(piece)
    require abs(sum(abs(signedArea(p)) for p in pieces) - 0.01) <= 1e-8
    require lengthSquared(cross(Uaxis, Vaxis)) >= 1e-16



Once the UV map is known, reproduce the vertex-stage adjustments. First scale and shift the lens-local point using the live material values:

Code:

    localPoint = localPoint * scales.x + shiftDirection.xyz * shifts.x

There is another vertex-stage adjustment: the lens object-to-world matrix's Y-axis length is made equal to its X-axis length while preserving their directions. Apply that to the composed lens matrix before transforming the local point into world space. This changes one matrix column, not the world-space Y coordinate of the point. Translation and the other columns remain unchanged.

Code:

    func shaderLensMatrix(lensObjectToWorld):
        M = copy(lensObjectToWorld)
        xLength = length(M.column(0).xyz)
        yLength = length(M.column(1).xyz)
        require xLength > 1e-6 and yLength > 1e-6
        M.column(1).xyz *= xLength / yLength
        return M

This is why using only the renderer's bounding rectangle, or applying a guessed FOV multiplier, misses part of what the shader actually draws. The next section supplies lensObjectToWorld; section 7 uses these pieces for the complete projection.

6. Keep the lens pose consistent with rendering

Compose the actual lens Transform's parent chain, preserving ADS animation, recoil and sway. From the native Transform, read the hierarchy pointer at +0x70 and its four-byte index at +0x78. The hierarchy has a parent-index array pointer at +0x40 and a transform-node array pointer at +0x68. Each node is 48 bytes: position at +0, quaternion XYZW at +16 and scale at +32. Position and scale use the first three floats of their four-float slots. Follow parent indices until 0xFFFFFFFF, collecting the lens node first and the root last.


Code:

    func transformNodeAddress(nativeTransform):
        hierarchy = readPtr(nativeTransform + 0x70)
        index = readU32(nativeTransform + 0x78)
        require index < 65536
        return readPtr(hierarchy + 0x68) + index * 48
     
    func lensChain(nativeTransform):
        hierarchy = readPtr(nativeTransform + 0x70)
        index = readU32(nativeTransform + 0x78)
        parents = readPtr(hierarchy + 0x40)
        nodes = readPtr(hierarchy + 0x68)
        chain = []
        seen = set()
        while index != 0xFFFFFFFF:
            require index < 65536 and index not in seen and len(chain) < 64
            seen.add(index)
            chain.append(nodes + index * 48)
            index = readU32(parents + index * 4)
        return chain
     
    func composeLens(chain, liveNodes, fovNodeAddresses, intendedScale):
        M = identity4()
        for address in chain:  // lens -> parent -> ... -> root
            node = liveNodes[address]  // 48 bytes from the current paired batch
            position = vec3At(node, 0)
            rotation = quaternionAt(node, 16)  // x,y,z,w
            scale = vec3At(node, 32)
            require allFinite(position, rotation, scale)
            require 0.5 <= lengthSquared(rotation) <= 1.5
            if address in fovNodeAddresses:
                require abs(scale.x - 1) <= 0.001 and abs(scale.y - 1) <= 0.001
                require 0.1 <= intendedScale <= 3 and 0.1 <= scale.z <= 3
                scale.z = intendedScale
            // TRS = translation * quaternionRotation * diagonalScale.
            M = TRS(position, rotation, scale) * M
        return M



Some weapon ancestors receive temporary render-time FOV scales, then reset. I normalize local Z scale to the live Player.RibcageScaleCurrent only on verified HandsHierarchy.Self, PlayerBones.Ribcage.Original and PlayerBones.Weapon_Root_Third nodes in that ancestor chain. Resolve HandsHierarchy.Self through Player._handsController, then ItemHandsController._handsHierarchy, then TransformLinks.Self. Resolve the other two from Player.PlayerBody.PlayerBones. Ribcage is a wrapper whose Original field supplies the Transform. Convert each managed Transform through +0x10, obtain its node address with transformNodeAddress, and compare that address against the lens chain. Do not identify these ancestors by a scale value or by their array index alone.

Code:

    Local player
      -> HandsController -> HandsHierarchy -> Self
      -> PlayerBody -> PlayerBones
           -> Ribcage -> Original
           -> Weapon_Root_Third
      -> RibcageScaleCurrent: live float32 intended Z scale
     
    fovNodeAddresses = node addresses of those three verified Transforms
    // Only addresses actually present in lensChain receive the scale correction.
    require handsSelfNodeAddress in chain[1:]  // must be a lens ancestor

Leave unrelated transforms unchanged. This normalization happens while composing the hierarchy; the shader's matrix-axis adjustment described above is applied afterward. They are separate operations. Keep the full composed matrix rather than combining parent scales component-by-component: rotations and nonuniform scales can otherwise produce the wrong basis. This corrects a known source state rather than smoothing away real weapon animation.

Camera consistency is a separate check. Read each native camera's GameObject pointer at +0x58, then use component(gameObject, U + 0x19CEBC0, 256) to find its Transform. The larger component limit matters because the main-camera object can have more components than the lens object. Reconstruct its world position and rotation with the same hierarchy layout. A camera's view matrix must send its own world position to approximately (0, 0, 0). Compare rotation axes too, composing the quaternions as parentRotation * childRotation without transform scale. For Unity's view convention, the world-space axes implied by the view are row 0 XYZ, row 1 XYZ and negative row 2 XYZ. I allow 1 mm of position disagreement and 0.05 degrees of angular disagreement. This compares two representations of the same camera, not the main camera against the optic camera.

Code:

    cameraOriginError = length((view * vec4(cameraWorldPosition, 1)).xyz)
    viewAxes = [view.row(0).xyz, view.row(1).xyz, -view.row(2).xyz]
    angleError = max(degrees(atan2(length(cross(a, b)), dot(a, b)))
                     for a,b in zip(transformRotationAxes, viewAxes))
    consistent = cameraOriginError <= 0.001 and angleError <= 0.05

Check the active sight, camera identities and intended FOV scale before and after acquiring the moving data. A changed identity requires route discovery again; a pose disagreement requires another whole paired sample. I bound these retries to 6 ms. Do not combine the main camera from one failed attempt with the optic or lens pose from another, or rapidly alternate between a rejected optic mapping and full-screen optic projection. Agreement reduces mixed-phase samples; it does not prove that the batch captured an atomic frame.

For remaining small root-position outliers, compare the HandsHierarchy.Self root relative to the main camera against trusted recent motion, not against screen pixels. Briefly extrapolate only its translation when confidence is sufficient, leaving the lens's descendant animation and rotations live. I use correction limits of 20 mm and 50 ms, not universal constants. The correction is predictedCameraLocalRoot - measuredCameraLocalRoot; rotate that vector back to world space using the inverse main view's rotational part and add it to the composed lens matrix's translation. Never train on predicted replacements, repeatedly extend their deadline, or suppress genuine sustained movement. Reset history when the rig or zoom changes. If the camera/lens packet itself is inconsistent, do not assume a root-position filter can repair it. This is optional outlier rejection after the source corrections, not a requirement to smooth every sample.

7. Project onto the screen and clip

Move the shader-adjusted local point into world space using the corrected lens matrix, then project it through the main camera with normal perspective division and your usual screen-coordinate conversion. Reject invalid values and points behind either camera. The result follows the image on the moving lens; it does not stretch optic NDC across the whole monitor. The scope circle is only a drawing boundary, not the transform that positions the image.

Code:

    // Prepare M once per accepted sample, after the section 6 corrections.
    M = shaderLensMatrix(lensObjectToWorld)
     
    func projectOptic(worldPoint, opticVP, mainVP, M, width, height):
        opticClip = opticVP * vec4(worldPoint, 1)
        if not allFinite(opticClip) or opticClip.w <= 0.001:
            return none
        opticNDC = opticClip.xy / opticClip.w
        meshUV = opticNDC * 0.05 + 0.5
        local = localFromUV(meshUV)  // validated affine map from section 5
        local = local * scales.x + shiftDirection.xyz * shifts.x
        worldOnLens = M * vec4(local, 1)
        screenClip = mainVP * worldOnLens
        if not allFinite(screenClip) or screenClip.w <= 0.001:
            return none
        ndc = screenClip.xy / screenClip.w
        return vec2((ndc.x + 1) * width * 0.5,
                    (1 - ndc.y) * height * 0.5)

The affine map can produce an off-lens coordinate for a point outside the optic image. Leave that coordinate available for line clipping rather than rejecting every endpoint outside NDC [-1, 1]. A line may cross the visible scope even if an endpoint is outside it. The mapping's validated region and the drawing boundary determine which part may actually be shown.

For efficiency, I combine the affine map, shader adjustments, lens pose and both cameras into one projection matrix per accepted sample. The following is algebraically equivalent to projectOptic. A vec4 ending in 0 represents a direction, so translation does not affect U and V; a vec4 ending in 1 represents the center point.


Code:

    HU = mainVP * M * vec4(Uaxis * scales.x * 0.05, 0)
    HV = mainVP * M * vec4(Vaxis * scales.x * 0.05, 0)
    HC = mainVP * M * vec4(center * scales.x + shiftDirection.xyz * shifts.x, 1)
    require allFinite(HU, HV, HC)
    require HC.w - abs(HU.w) - abs(HV.w) > 0.001
     
    combined = copy(opticVP)
    for row in [0, 1, 3]:  // output X, Y and W
        combined.row(row) = (HU[row] * opticVP.row(0)
                          + HV[row] * opticVP.row(1)
                          + HC[row] * opticVP.row(3)) / HC.w
     
    // Still check the original optic clip W before using this mapping.
    // Then use combined for X/W, Y/W and the usual screen conversion.
    // It is a screen-projection mapping, not a scene-depth matrix.
     
    imageQuad = []
    for x,y in [(-1,-1), (1,-1), (1,1), (-1,1)]:
        corner = HC + HU * x + HV * y
        imageQuad.append(corner.xy / corner.w)



Project the image corners through the same mapping and clip against the visible lens opening and screen. I approximate the opening with an ellipse fitted to the renderer's projected bounds; those bounds control clipping, not image placement or zoom. Read the renderer's world bounds at nativeLens +0xE8: center XYZ followed by extents XYZ, all float32. Extents are half-sizes. Project its eight corners, center plus every combination of positive/negative extents, with the paired main VP. The minimum and maximum screen coordinates give an enclosing rectangle. Its midpoint is the ellipse center, and half its width/height are the radii.

Code:

    ellipse = []
    for i in range(48):
        angle = 2 * PI * i / 48
        pixel = ellipseCenter + vec2(radiusX * cos(angle), radiusY * sin(angle))
        ellipse.append(vec2(2 * pixel.x / width - 1, 1 - 2 * pixel.y / height))
     
    // All polygons below are in main-screen NDC, not optic-image NDC.
    screen = [(-1,-1), (1,-1), (1,1), (-1,1)]
    mask = clipPolygon(counterclockwise(ellipse), counterclockwise(imageQuad))
    mask = clipPolygon(mask, screen)
    require len(mask) >= 3 and abs(signedArea(mask)) > 1e-12

Keep partial visibility when leaning. Clip line segments at the boundary rather than discarding a whole skeleton because an endpoint is outside. For a convex mask, represent a line as P(t) = A + t(B - A), starting with t in [0, 1]. Each counterclockwise mask edge requires cross2(edgeDirection, P(t) - edgeStart) >= 0. Intersect those inequalities to obtain the visible interval. This is the segment equivalent of the polygon clipping above.


Code:

    func clipSegment(A, B, mask):
        low, high = 0, 1
        for each edge (a, b) of mask:
            start = cross2(b - a, A - a)
            slope = cross2(b - a, B - A)
            if abs(slope) < 1e-12:
                if start < 0:
                    return none
                continue
            t = -start / slope
            if slope > 0:
                low = max(low, t)
            else:
                high = min(high, t)
            if low > high:
                return none
        return low, high



Use scoped projection inside this mask and main-camera projection outside it. These are two separately projected and clipped passes, not a choice made once per player. For the main-camera pass, remove the interval inside the mask; the remaining zero, one or two pieces stay visible. A segment crossing a camera's near plane needs homogeneous near-plane clipping before perspective division. Never connect a behind-camera endpoint to a projected endpoint. The ellipse is an approximation of the opening, not a reconstruction of every pixel of the game's scope mask.

The complete update is: resolve and cache the lens mesh, affine UV map, material-vector addresses and Transform parent addresses when the active optic changes; acquire both cameras, live TRS nodes, intended FOV scale, material vectors and bounds together; reject inconsistent packets; compose the corrected hierarchy; apply the shader math; build the projection and clipping mask; publish them together with the paired main camera. Keep mesh data and lookup information cached, but do not freeze moving inputs. Guard identities and array pointers/counts, not the contents of animated material vectors or transforms. A changed zoom invalidates live projection/history, while a changed mesh or material route requires rediscovery. Publish one immutable accepted packet so drawing cannot mix a new camera with an old lens mapping.

As a quick check, optic NDC (0, 0) must land at the shader-adjusted mesh-UV center, and the four NDC corners must agree with imageQuad. Test that before drawing a skeleton. If the image has the right zoom but drifts while walking, inspect the paired poses and FOV-node correction. If it is consistently too large or offset, inspect the UV mapping and live material values. If only the drawing boundary is wrong, inspect the projected bounds and clipping; changing zoom math will not fix the boundary.