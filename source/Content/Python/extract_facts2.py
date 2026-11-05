"""
UnrealVis fact extraction v2 — fixes tri-count API + proper BP component enumeration.
Tools -> Execute Python Script -> pick this file. Filter Output Log by [F2].
"""
import unreal

def L(s=""):
    unreal.log("[F2] " + str(s))

L("=" * 56)
L("FACT EXTRACTION v2")
L("=" * 56)

# ---------- 1) STATIC MESHES: tri/vert per LOD (StaticMeshEditorSubsystem) ----------
L("")
L("[MESHES]  name | LOD tris | verts(LOD0) | numLODs")
sms = None
try:
    sms = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
except Exception as e:
    L("  subsystem load failed: %s" % e)

for p in unreal.EditorAssetLibrary.list_assets("/Game/Assets/Meshes", recursive=True, include_folder=False):
    a = unreal.EditorAssetLibrary.load_asset(p)
    if not isinstance(a, unreal.StaticMesh):
        continue
    name = p.split(".")[-1]
    # lod count
    nlods = None
    try:
        nlods = sms.get_lod_count(a)
    except Exception:
        try:
            nlods = a.get_num_lods()
        except Exception:
            nlods = 1
    lods_iter = nlods if isinstance(nlods, int) and nlods > 0 else 1
    tri_parts = []
    for lod in range(lods_iter):
        t = "?"
        try:
            t = sms.get_number_triangles(a, lod)
        except Exception as e:
            t = "err:%s" % str(e)[:30]
        tri_parts.append("LOD%d=%s" % (lod, t))
    v0 = "?"
    try:
        v0 = sms.get_number_verts(a, 0)
    except Exception:
        pass
    L("  %-16s | %s | verts0=%s | nLODs=%s" % (name, " ".join(tri_parts), v0, nlods))

# ---------- 2) BP_Ribosome components via SubobjectDataSubsystem ----------
L("")
L("[BP_RIBOSOME components (SubobjectDataSubsystem)]")
try:
    bp = unreal.EditorAssetLibrary.load_asset("/Game/Blueprint/BP_Ribosome")
    sds = unreal.get_engine_subsystem(unreal.SubobjectDataSubsystem)
    handles = sds.k2_gather_subobject_data_for_blueprint(bp)
    if not handles:
        L("  (no subobjects returned)")
    for h in handles:
        try:
            data = unreal.SubobjectDataBlueprintFunctionLibrary.get_data(h)
            obj = unreal.SubobjectDataBlueprintFunctionLibrary.get_object(data)
            if obj:
                L("  %s : %s" % (obj.get_name(), obj.get_class().get_name()))
        except Exception as e:
            L("  handle err: %s" % str(e)[:60])
except Exception as e:
    L("  failed: %s" % e)

# ---------- 3) same for BP_RibosomeSpawn + S_Atom (candidate atom spawners) ----------
for path in ["/Game/Maps/3DRenderComponent/BP_RibosomeSpawn", "/Game/Blueprint/S_Atom"]:
    L("")
    L("[%s components]" % path.split("/")[-1])
    try:
        bp = unreal.EditorAssetLibrary.load_asset(path)
        if bp is None:
            L("  (asset not found)")
            continue
        sds = unreal.get_engine_subsystem(unreal.SubobjectDataSubsystem)
        handles = sds.k2_gather_subobject_data_for_blueprint(bp)
        if not handles:
            L("  (no subobjects)")
        for h in handles:
            try:
                data = unreal.SubobjectDataBlueprintFunctionLibrary.get_data(h)
                obj = unreal.SubobjectDataBlueprintFunctionLibrary.get_object(data)
                if obj:
                    L("  %s : %s" % (obj.get_name(), obj.get_class().get_name()))
            except Exception:
                pass
    except Exception as e:
        L("  failed: %s" % e)

L("")
L("DONE v2.")
