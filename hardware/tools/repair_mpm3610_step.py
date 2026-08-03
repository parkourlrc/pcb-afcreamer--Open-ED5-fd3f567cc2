#!/usr/bin/env python3
"""Recenter and colour the Adafruit MPM3610 breakout STEP model."""

from __future__ import annotations

import argparse
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


BOARD_WIDTH_MM = 10.16
BOARD_LENGTH_MM = 17.145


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
        "--eagle-board",
        type=Path,
        help="Optional Adafruit Eagle .brd source for adding silkscreen logo geometry.",
    )
    args = parser.parse_args()

    sys.path.insert(0, str(args.cadquery_path))

    import cadquery as cq  # noqa: PLC0415
    from OCP.BRep import BRep_Builder  # noqa: PLC0415
    from OCP.IFSelect import IFSelect_RetDone  # noqa: PLC0415
    from OCP.Quantity import Quantity_Color, Quantity_TOC_RGB  # noqa: PLC0415
    from OCP.STEPCAFControl import STEPCAFControl_Writer  # noqa: PLC0415
    from OCP.TopoDS import TopoDS_Compound  # noqa: PLC0415
    from OCP.TCollection import TCollection_ExtendedString  # noqa: PLC0415
    from OCP.TDocStd import TDocStd_Document  # noqa: PLC0415
    from OCP.XCAFDoc import (  # noqa: PLC0415
        XCAFDoc_ColorGen,
        XCAFDoc_ColorSurf,
        XCAFDoc_DocumentTool,
    )

    model = cq.importers.importStep(str(args.input)).val()
    solids = model.Solids()
    if len(solids) < 2:
        raise RuntimeError(f"Expected a compound model with sub-solids, found {len(solids)}")

    tx = -BOARD_WIDTH_MM / 2
    ty = -BOARD_LENGTH_MM / 2

    colours = {
        "board": (0.345, 0.071, 0.408),  # #581268, user-selected buck PCB purple
        "large_black": (0.02, 0.02, 0.018),
        "dark_grey": (0.12, 0.12, 0.12),
        "ceramic": (0.72, 0.67, 0.58),
        "metal": (0.72, 0.72, 0.68),
        "silkscreen": (0.90, 0.88, 0.82),
    }

    def text_shape(label: str, x: float, y: float, size: float, rotation: float = 0.0):
        shape = cq.Workplane("XY").text(label, size, 0.035, combine=True).val()
        shape = shape.rotate((0, 0, 0), (0, 0, 1), rotation)
        return shape.translate((x + tx, y + ty, 1.585)).wrapped

    def box_shape(x1: float, y1: float, x2: float, y2: float):
        width = abs(x2 - x1)
        height = abs(y2 - y1)
        if width <= 0 or height <= 0:
            return None
        cx = (x1 + x2) / 2 + tx
        cy = (y1 + y2) / 2 + ty
        return cq.Workplane("XY").box(width, height, 0.025).translate((cx, cy, 1.585)).val().wrapped

    def source_logo_shapes(eagle_board: Path | None):
        if not eagle_board or not eagle_board.exists():
            return []
        root = ET.parse(eagle_board).getroot()
        package = root.find('.//package[@name="ADAFRUIT_2.5MM"]')
        element = root.find('.//element[@package="ADAFRUIT_2.5MM"]')
        if package is None or element is None:
            return []
        ex = float(element.attrib["x"])
        ey = float(element.attrib["y"])

        shapes = []
        for rect in package.findall('rectangle'):
            if rect.attrib.get("layer") != "21":
                continue
            x1 = float(rect.attrib["x1"])
            y1 = float(rect.attrib["y1"])
            x2 = float(rect.attrib["x2"])
            y2 = float(rect.attrib["y2"])
            # U$11 places the Adafruit bitmap package at R90 in the board source.
            corners = [(-y1 + ex, x1 + ey), (-y2 + ex, x1 + ey), (-y1 + ex, x2 + ey), (-y2 + ex, x2 + ey)]
            xs = [c[0] for c in corners]
            ys = [c[1] for c in corners]
            shape = box_shape(min(xs), min(ys), max(xs), max(ys))
            if shape is not None:
                shapes.append(shape)
        return shapes

    labelled_shapes = []
    for index, solid in enumerate(solids):
        shifted = solid.translate((tx, ty, 0)).wrapped
        if index == 0:
            colour_name = "board"
        elif index == 6:
            colour_name = "large_black"
        elif index in {1, 2}:
            colour_name = "dark_grey"
        elif index in {3, 4, 5}:
            colour_name = "ceramic"
        else:
            colour_name = "metal"
        labelled_shapes.append((shifted, colour_name))

    silk_shapes = [
        text_shape("GND", 1.524, 0.762, 0.62),
        text_shape("3V", 3.81, 0.762, 0.72),
        text_shape("Vin", 6.35, 0.762, 0.72),
        text_shape("En", 9.017, 0.762, 0.72),
        text_shape("MPM\n3610", 8.636, 13.081, 0.72, -90),
    ]
    silk_shapes.extend(source_logo_shapes(args.eagle_board))
    labelled_shapes.extend((shape, "silkscreen") for shape in silk_shapes)

    builder = BRep_Builder()
    compound = TopoDS_Compound()
    builder.MakeCompound(compound)
    for shape, _colour_name in labelled_shapes:
        builder.Add(compound, shape)

    doc = TDocStd_Document(TCollection_ExtendedString("XmlXCAF"))
    shape_tool = XCAFDoc_DocumentTool.ShapeTool_s(doc.Main())
    colour_tool = XCAFDoc_DocumentTool.ColorTool_s(doc.Main())
    root_label = shape_tool.AddShape(compound, False)

    def quantity_colour(name: str) -> Quantity_Color:
        r, g, b = colours[name]
        return Quantity_Color(r, g, b, Quantity_TOC_RGB)

    for shape, colour_name in labelled_shapes:
        label = shape_tool.AddSubShape(root_label, shape)
        colour = quantity_colour(colour_name)
        colour_tool.SetColor(label, colour, XCAFDoc_ColorSurf)
        colour_tool.SetColor(label, colour, XCAFDoc_ColorGen)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    writer = STEPCAFControl_Writer()
    writer.SetColorMode(True)
    writer.SetNameMode(True)
    writer.SetLayerMode(True)
    if not writer.Transfer(doc):
        raise RuntimeError("Could not transfer XCAF document for STEP export")
    if writer.Write(str(args.output)) != IFSelect_RetDone:
        raise RuntimeError(f"Could not write STEP file: {args.output}")

    print(f"source_solids={len(solids)}")
    print(f"silkscreen_shapes={len(silk_shapes)}")
    print("board_colour=#581268")
    print(f"translation=({tx:.6f},{ty:.6f},0.000000)")
    print(f"output={args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
