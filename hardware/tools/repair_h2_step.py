#!/usr/bin/env python3
"""Recenter the ESP32-H2 SuperMini STEP model while preserving STEP colours."""

from __future__ import annotations

import argparse
import sys
import tempfile
from pathlib import Path


UPSTREAM_BOARD_BLUE = "0.188235296286,0.23137255388,0.588235291739"
PHYSICAL_BOARD_GREEN = "0.035294117647,0.21568627451,0.176470588235"


def remove_upstream_stray_plate(source: Path) -> Path:
    """Drop the known thin stray plate from the upstream AP242 representation."""
    text = source.read_text(encoding="latin1")
    needle = "#2999,#3000"
    if needle not in text:
        raise RuntimeError(
            "Could not find upstream stray-plate representation hook; "
            "the source STEP may have changed."
        )

    cleaned = text.replace(needle, "#2999", 1)
    temp = tempfile.NamedTemporaryFile(
        mode="w", suffix=".step", prefix="h2-supermini-clean-", delete=False, encoding="latin1"
    )
    with temp:
        temp.write(cleaned)
    return Path(temp.name)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--cadquery-path",
        type=Path,
        default=Path("/tmp/cadquery-step-tools"),
        help="Path containing the temporary OpenCascade/CadQuery install.",
    )
    parser.add_argument(
        "--z-bottom",
        type=float,
        default=0.0,
        help="Desired bottom Z for the main module body after translation.",
    )
    args = parser.parse_args()

    sys.path.insert(0, str(args.cadquery_path))
    from OCP.BRepBndLib import BRepBndLib  # noqa: PLC0415
    from OCP.Bnd import Bnd_Box  # noqa: PLC0415
    from OCP.IFSelect import IFSelect_RetDone  # noqa: PLC0415
    from OCP.STEPCAFControl import STEPCAFControl_Reader, STEPCAFControl_Writer  # noqa: PLC0415
    from OCP.TCollection import TCollection_ExtendedString  # noqa: PLC0415
    from OCP.TDF import TDF_Label, TDF_LabelSequence  # noqa: PLC0415
    from OCP.TDocStd import TDocStd_Document  # noqa: PLC0415
    from OCP.TopLoc import TopLoc_Location  # noqa: PLC0415
    from OCP.XCAFDoc import XCAFDoc_DocumentTool  # noqa: PLC0415
    from OCP.gp import gp_Trsf, gp_Vec  # noqa: PLC0415

    cleaned_input = remove_upstream_stray_plate(args.input)

    doc = TDocStd_Document(TCollection_ExtendedString("XmlXCAF"))
    reader = STEPCAFControl_Reader()
    reader.SetColorMode(True)
    reader.SetNameMode(True)
    reader.SetLayerMode(True)
    if reader.ReadFile(str(cleaned_input)) != IFSelect_RetDone:
        raise RuntimeError(f"Could not read STEP file: {args.input}")
    if not reader.Transfer(doc):
        raise RuntimeError(f"Could not transfer STEP file into XCAF document: {args.input}")

    shape_tool = XCAFDoc_DocumentTool.ShapeTool_s(doc.Main())
    roots = TDF_LabelSequence()
    shape_tool.GetFreeShapes(roots)
    if roots.Length() != 1:
        raise RuntimeError(f"Expected one free root shape, found {roots.Length()}")

    root = roots.Value(1)
    shape = shape_tool.GetShape_s(root)
    bbox = Bnd_Box()
    BRepBndLib.Add_s(shape, bbox)
    xmin, ymin, zmin, xmax, ymax, zmax = bbox.Get()

    # The upstream board body is 18.0 x 23.6 mm. Its center is the natural module anchor.
    body_center_x = 9.0
    body_center_y = 11.8
    dz = args.z_bottom - (-0.01)

    transform = gp_Trsf()
    transform.SetTranslation(gp_Vec(-body_center_x, -body_center_y, dz))
    ref_label = TDF_Label()
    if not shape_tool.SetLocation(root, TopLoc_Location(transform), ref_label):
        raise RuntimeError("Could not apply root STEP location transform")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    writer = STEPCAFControl_Writer()
    writer.SetColorMode(True)
    writer.SetNameMode(True)
    writer.SetLayerMode(True)
    if not writer.Transfer(doc):
        raise RuntimeError("Could not transfer XCAF document for STEP export")
    if writer.Write(str(args.output)) != IFSelect_RetDone:
        raise RuntimeError(f"Could not write STEP file: {args.output}")

    # The source model's PCB substrate is a bright blue. Match the rich dark green
    # seen on the physical ESP32-H2 SuperMini used by this project.
    output_text = args.output.read_text(encoding="latin1")
    if UPSTREAM_BOARD_BLUE not in output_text:
        raise RuntimeError("Could not find upstream PCB substrate colour in exported STEP")
    args.output.write_text(
        output_text.replace(UPSTREAM_BOARD_BLUE, PHYSICAL_BOARD_GREEN), encoding="latin1"
    )

    print("removed_stray_step_reference=#3000")
    print("board_colour=#09372d")
    print(f"input_bbox=({xmin:.6f},{ymin:.6f},{zmin:.6f})..({xmax:.6f},{ymax:.6f},{zmax:.6f})")
    print(f"translation=({-body_center_x:.6f},{-body_center_y:.6f},{dz:.6f})")
    print(f"output={args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
