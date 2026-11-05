"""
UnrealVis fact extraction — run inside UE 5.3 editor.
Tools -> Execute Python Script -> pick this file. Output in Output Log.
Extracts: static-mesh tri counts, Nanite flags, BP_Ribosome components/instancing,
and lists widgets that may host the range-slider (whisker).
"""
import unreal

def L(s=""):
    unreal.log("[FACTS] " + str(s))

def prop(obj, name, default="?"):
    try:
        return obj.get_editor_property(name)
    except Exception as e:
        return "err:%s" % e

L("=" * 58)
L("UNREALVIS FACT EXTRACTION")
L("=" * 58)

# ---------- 1) STATIC MESHES: tri count + Nanite ----------
L("")
L("[STATIC MESHES]  name | LOD0_tris | verts | numLODs | Nanite")
for p in unreal.EditorAssetLibrary.list_assets("/Game/Assets/Meshes", recursive=True, include_folder=False):
    a = unreal.EditorAssetLibrary.load_asset(p)
    if not isinstance(a, unreal.StaticMesh):
        continue
    name = p.split(".")[-1]
    # LOD count
    try:
        nlods = a.get_num_lods()
    except Exception:
        nlods = "?"
    # triangles / verts (try direct, then editor-lib fallback)
    tris = verts = "?"
    try:
        tris = a.get_num_triangles(0)
        verts = a.get_num_vertices(0)
    except Exception:
        try:
            tris = unreal.EditorStaticMeshLibrary.get_number_triangles(a, 0)
            verts = unreal.EditorStaticMeshLibrary.get_number_vertices(a, 0)
        except Exception as e:
            tris = "err:%s" % e
    # Nanite
    nanite = "?"
    try:
        ns = a.get_editor_property("nanite_settings")
        nanite = bool(ns.get_editor_property("enabled"))
    except Exception as e:
        nanite = "err:%s" % e
    L("  %-16s | %s | %s | %s | Nanite=%s" % (name, tris, verts, nlods, nanite))

# ---------- 2) BP_Ribosome: components + instancing ----------
L("")
L("[BP_RIBOSOME components]")
try:
    bp = unreal.EditorAssetLibrary.load_asset("/Game/Blueprint/BP_Ribosome")
    gen = bp.generated_class()
    cdo = unreal.get_default_object(gen)
    found = False
    for comp in cdo.get_components_by_class(unreal.ActorComponent):
        found = True
        cname = comp.get_class().get_name()
        line = "  %s : %s" % (comp.get_name(), cname)
        # instancing detail
        if isinstance(comp, unreal.InstancedStaticMeshComponent):
            try:
                cnt = comp.get_instance_count()
            except Exception:
                cnt = "?"
            try:
                ncd = prop(comp, "num_custom_data_floats", "?")
            except Exception:
                ncd = "?"
            sm = prop(comp, "static_mesh", None)
            smn = sm.get_name() if sm else "None"
            line += "  [ISM/HISM instances=%s custom_data_floats=%s mesh=%s]" % (cnt, ncd, smn)
        L(line)
    if not found:
        L("  (no components via CDO — SCS components may not enumerate; inspect BP manually)")
except Exception as e:
    L("  introspection failed: %s" % e)

# ---------- 3) Widgets that may host the range-slider (whisker) ----------
L("")
L("[WIDGET BLUEPRINTS in /Game/UI]")
try:
    for p in unreal.EditorAssetLibrary.list_assets("/Game/UI", recursive=True, include_folder=False):
        a = unreal.EditorAssetLibrary.load_asset(p)
        if a is None:
            continue
        cn = a.get_class().get_name()
        if "Widget" in cn or "WidgetBlueprint" in cn:
            L("  %-28s (%s)" % (p.split(".")[-1], cn))
except Exception as e:
    L("  widget scan failed: %s" % e)

L("")
L("DONE. Copy the [FACTS] lines back.")
