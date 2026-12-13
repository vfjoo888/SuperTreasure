using BfresLibrary;
using BfresLibrary.PlatformConverters;
using BfresLibrary.GX2;
using System;
using System.Linq;
using System.IO;
using System.Text;

static void Require(bool ok, string item)
{
    if (!ok) throw new InvalidDataException(item);
}

static ResFile LoadWiiU(string path)
{
    var file = new ResFile(path);
    Require(!file.IsPlatformSwitch, path);
    foreach (BfresLibrary.WiiU.Texture tex in file.Textures.Values)
    {
        if (tex.Dim == GX2SurfaceDim.DimCube && tex.Depth == 6)
            tex.ArrayLength = 6;
        else
            Require(tex.Dim == GX2SurfaceDim.Dim2D && tex.ArrayLength == 1, tex.Name);
    }
    return file;
}

// The bundled BNTX writer can overwrite the last bytes of a name with
// a string offset. Restore ASCII names in place before serializing BFRES.
static void RestoreNames(byte[] data, string[] names)
{
    int Offset(int p) => checked((int)BitConverter.ToInt64(data, p));
    Require(BitConverter.ToInt32(data, 36) == names.Length, "BNTX count");
    int table = Offset(40);
    for (int i = 0; i < names.Length; ++i)
    {
        int p = Offset(Offset(table + i * 8) + 96);
        string name = names[i];
        Require(name.All(char.IsAscii) && BitConverter.ToUInt16(data, p) == name.Length, name);
        Encoding.ASCII.GetBytes(name).CopyTo(data, p + 2);
        data[p + 2 + name.Length] = 0;
    }
}

static void Verify(ResFile source, ResFile result)
{
    Require(result.IsPlatformSwitch && result.VersionMajor == 8 &&
        result.VersionMajor2 == 0 && result.VersionMinor == 1 && result.VersionMinor2 == 1,
        "Expected Captain Toad Switch BFRES version");
    Require(source.Models.Count == result.Models.Count &&
        source.Textures.Count == result.Textures.Count, "Resource count");
    foreach (var model in source.Models.Values)
    {
        var converted = result.Models[model.Name];
        Require(model.Materials.Keys.SequenceEqual(converted.Materials.Keys) &&
            model.Shapes.Count == converted.Shapes.Count &&
            model.VertexBuffers.Count == converted.VertexBuffers.Count, model.Name);
        for (int i = 0; i < model.VertexBuffers.Count; ++i)
        {
            var positions = model.VertexBuffers[i].GetPositions(source);
            Require(positions.Length > 0 &&
                positions.SequenceEqual(converted.VertexBuffers[i].GetPositions(result)), model.Name);
        }
        foreach (var shape in model.Shapes.Values)
        {
            var other = converted.Shapes[shape.Name];
            Require(shape.MaterialIndex == other.MaterialIndex &&
                shape.Meshes.Count == other.Meshes.Count, shape.Name);
            for (int i = 0; i < shape.Meshes.Count; ++i)
                Require(shape.Meshes[i].GetIndices().SequenceEqual(other.Meshes[i].GetIndices()), shape.Name);
        }
    }
    foreach (var tex in source.Textures.Values)
    {
        var other = result.Textures[tex.Name];
        Require(tex.Width == other.Width && tex.Height == other.Height &&
            tex.MipCount == other.MipCount && tex.ArrayLength == other.ArrayLength, tex.Name);
        for (int face = 0; face < tex.ArrayLength; ++face)
        for (int mip = 0; mip < tex.MipCount; ++mip)
        {
            var data = tex.GetDeswizzledData(face, mip);
            Require(data.Length > 0 && data.SequenceEqual(other.GetDeswizzledData(face, mip)),
                $"{tex.Name} face {face} mip {mip}");
        }
    }
}

// --merge-anims <donor> <target> <out>: copy the donor's skeletal animations that
// the target lacks, when every animated bone exists at the same index in both.
// Switch GreenStarGoalItem lacks GoalPosePair and friends, so it stays still.
if (args[0] == "--screenshots")
{
    foreach (string path in Directory.EnumerateFiles(args[1], "*.gtx"))
    {
        byte[] raw = File.ReadAllBytes(path);
        uint Word(int off) => System.Buffers.Binary.BinaryPrimitives.ReadUInt32BigEndian(raw.AsSpan(off,4));
        Require(raw.Length == 739360 && Word(0) == 0x47667832 && Word(68) == 560 && Word(72) == 315
            && Word(84) == 0x1a && Word(112) == 4 && Word(124) == 576 && Word(2032) == 12
            && Word(2036) == 0xb4000, "Unexpected Wii U course thumbnail");
        var rgba = BfresLibrary.Swizzling.GX2.deswizzle(560,315,1,320,26,0,1,4,Word(116),576,32,0,0,raw[2048..^32]);
        var file = new Syroot.NintenTools.NSW.Bntx.BntxFile(new MemoryStream(File.ReadAllBytes(args[2])));
        var tex = file.Textures.Single();
        string name = Path.GetFileNameWithoutExtension(path);
        file.Name = name;
        tex.Name = name;
        file.TextureDict.Clear();
        file.TextureDict.Add(name);
        byte[] tiled = BfresLibrary.Swizzling.TegraX1Swizzle.swizzle(560,315,1,1,1,1,1,4,0,4,rgba);
        Require(tiled.Length == tex.TextureData[0][0].Length, "Unexpected Switch thumbnail layout");
        tex.TextureData[0][0] = tiled;
        using var buffer = new MemoryStream();
        file.Save(buffer);
        byte[] result = buffer.ToArray();
        var check = new Syroot.NintenTools.NSW.Bntx.BntxFile(new MemoryStream(result));
        Require(check.Textures.Single().Name == name && check.Textures.Single().TextureData[0][0].SequenceEqual(tiled),
                "Thumbnail round trip");
        File.WriteAllBytes(Path.ChangeExtension(path, ".bntx"), result);
    }
    return;
}

if (args[0] == "--merge-anims")
{
    var donor = new ResFile(args[1]);
    var target = new ResFile(args[2]);
    Require(donor.IsPlatformSwitch && target.IsPlatformSwitch, "Expected Switch BFRES");
    var dsk = donor.Models.Values.First().Skeleton;
    var tsk = target.Models.Values.First().Skeleton;
    foreach (var anim in donor.SkeletalAnims.Values)
    {
        if (target.SkeletalAnims.ContainsKey(anim.Name) || !anim.BoneAnims.All(b =>
                tsk.Bones.ContainsKey(b.Name) && dsk.Bones.ContainsKey(b.Name) &&
                tsk.Bones.IndexOf(b.Name) == dsk.Bones.IndexOf(b.Name)))
            continue;
        target.SkeletalAnims.Add(anim.Name, anim);
        Console.WriteLine($"Added animation {anim.Name}");
    }
    using (var mem = new MemoryStream())
    {
        target.Save(mem);
        File.WriteAllBytes(args[3], mem.ToArray());
    }
    var check = new ResFile(args[3]);
    Require(check.SkeletalAnims.Count == target.SkeletalAnims.Count &&
        check.Textures.Keys.SequenceEqual(target.Textures.Keys), "Merged BFRES");
    return;
}

foreach (var path in Directory.EnumerateFiles(args[0], "*.bfres").OrderBy(p => p))
{
    var file = LoadWiiU(path);
    var names = file.Textures.Keys.ToArray();
    foreach (var model in file.Models.Values)
    foreach (var mat in model.Materials.Values)
    {
        if (mat.ShaderAssign.ShaderArchiveName == "RenderMaterial")
        {
            if (!mat.ShaderAssign.ShaderOptions.ContainsKey("cIsEnableMeshTransform"))
                mat.ShaderAssign.ShaderOptions.Add("cIsEnableMeshTransform", "0");
            foreach (string suffix in new[] { "Scale", "SizeX", "SizeZ", "TexSizeU", "TexSizeV" })
            {
                mat.SetRenderInfo("cHeightMap" + suffix, new float[] { suffix.StartsWith("Tex") ? 64f : 100f });
                if (!suffix.StartsWith("Tex"))
                    mat.SetShaderParameter("uHeightMap" + suffix, ShaderParamType.Float, 100f);
            }
        }
        var blend = mat.RenderState.BlendControl;
        // Approximate the second alpha source for the grass edges, as
        // in the Switch 3D World material. Needs visual confirmation.
        if (blend.AlphaDestinationBlend == GX2BlendFunction.OneMinusSource1Alpha &&
            Path.GetFileName(path).StartsWith("EnterCatMarioStep"))
            blend.AlphaDestinationBlend = GX2BlendFunction.OneMinusSourceAlpha;
    }
    file.ChangePlatform(true, 4096, 8, 0, 1, 1, ConverterHandle.SM3DW);
    if (names.Length > 0) RestoreNames(file.ExternalFiles["textures.bntx"].Data, names);
    file.Alignment = 12;
    string dst = Path.Combine(args[1], Path.GetFileName(path));
    file.Save(dst);
    var result = new ResFile(dst);
    Verify(LoadWiiU(path), result);
    Console.WriteLine($"Verified {Path.GetFileName(path)} {result.Textures.Count} textures {result.Models.Values.Sum(m => m.Shapes.Count)} shapes");
}
