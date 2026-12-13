"""Fusion 360 script: two-piece enclosure for the 90 x 62 mm ESP32 base PCB.

Coordinate system (millimetres): looking at 3D1.png from above, the board's
bottom-left corner is (0, 0); X points right, Y points toward the antenna end,
and Z points upward. The front wall at negative Y holds the USB/button openings.

Run from Fusion's Utilities > Scripts and Add-Ins. Each run creates a NEW design
with two independent components, so rerunning never changes an existing design.
Fusion's geometry API uses centimetres internally; all settings below are mm.
"""

import traceback

import adsk.core
import adsk.fusion


# ---- Edit these measurements after a first test print if necessary. ---------
PCB_W = 90.0
PCB_H = 62.0
PCB_THICKNESS = 1.6
PCB_SIDE_CLEARANCE = 0.5       # Per-side fit allowance; was 2.0 mm in V1.
WALL = 2.4
FLOOR = 2.4
PCB_UNDER_CLEARANCE = 3.6     # From inner floor to PCB underside; clears pins.
PCB_LEDGE_OVERLAP = 2.5       # Amount of PCB edge supported by the shelf.
BASE_HEIGHT = 29.0            # Conservative stack estimate; was 31.0 mm.
LID_THICKNESS = 2.4
OUTER_CORNER_RADIUS = 4.0

# The lid rim goes inside the base. Its two side sections bend as snap tabs.
LIP_DEPTH = 9.0
LIP_THICKNESS = 1.3
LIP_FIT_CLEARANCE = 0.35       # Clearance PER SIDE, not total.
SNAP_TAB_Y = PCB_H / 2         # One releasable latch on each X-side wall.
SNAP_TAB_WIDTH = 12.0         # Length of each flexible tab along Y.
SNAP_ISOLATION_GAP = 0.8      # Slot on either end of each tab.
SNAP_ROOT_REMAIN = 0.8        # Uncut lip just below the lid plate.
SNAP_NOSE_RADIUS = 0.85       # 0.50 mm interference after lip clearance.
SNAP_NOSE_ABOVE_TIP = 0.95   # Nose shoulder height above tab's lower tip.
SNAP_WINDOW_TOP_GAP = 0.35   # Vertical play before shoulder catches.
SNAP_WINDOW_BOTTOM_GAP = 2.0  # Approx. 3.2 mm-tall release opening.

# Positions estimated from the 90 x 62 mm top-view render. Window exposes the
# entire OLED carrier PCB, not merely the luminous pixels, to avoid contact.
OLED_X_MIN = 53.0
OLED_X_MAX = 80.4
OLED_Y_MIN = 24.0
OLED_Y_MAX = 52.0
OLED_WINDOW_MARGIN = 1.0

BUTTON_X = (52.2, 66.9, 81.6)
BUTTON_Y = 6.4                 # Reference; buttons themselves are not modelled.
BUTTON_SLOT_Z = 11.0
BUTTON_SLOT_RADIUS = 7.0      # A single finger-access capsule along front wall.

USB_X = 25.0                  # Confirmed by matching core-board header rows.
USB_PORT_BOTTOM_Z = 10.5      # Bottom of the original box opening.
USB_PORT_H = 16.0            # Keep the box front wall intact above the opening.
USB_PORT_W = 20.0             # Keep the original horizontal box opening width.
USB_LIP_RELIEF_EXTRA_W = 2.0  # Remove only the downward lip, 1 mm wider per side.
USB_LIP_RELIEF_INNER_Y = 8.0 # Relief reaches this far into the lid from PCB front Y=0.

# Core-board U3 addressable RGB LED, mapped from 3D7.png onto base-board
# 3D1.png using the two 2.54 mm header rows and the matching USB location.
# This is a VIEWING hole in the lid, not an opening over the base-board LEDs.
CORE_RGB_X = 33.2
CORE_RGB_Y = 28.5
CORE_RGB_VIEW_DIA = 11.0      # Larger than the LED package for photo error.
ADD_CORE_RGB_VIEW_HOLE = True

LED_X = (52.2, 66.9, 81.6)
LED_Y = 13.9
LED_VIEW_DIA = 5.0
ADD_LED_VIEW_HOLES = True
# -----------------------------------------------------------------------------


def _validate():
    if min(PCB_W, PCB_H, PCB_THICKNESS, WALL, FLOOR,
           PCB_UNDER_CLEARANCE, BASE_HEIGHT, LID_THICKNESS) <= 0:
        raise ValueError('All principal dimensions must be positive.')
    if PCB_LEDGE_OVERLAP <= 0 or PCB_LEDGE_OVERLAP >= min(PCB_W, PCB_H) / 2:
        raise ValueError('Invalid PCB ledge overlap.')
    if BASE_HEIGHT < FLOOR + PCB_UNDER_CLEARANCE + PCB_THICKNESS + 12:
        raise ValueError('BASE_HEIGHT leaves too little room above the PCB.')
    if LIP_THICKNESS < 0.8 or LIP_FIT_CLEARANCE < 0.15:
        raise ValueError('Lid lip or its print clearance is too small.')
    if LIP_DEPTH < 7.0 or SNAP_TAB_WIDTH < 6.0:
        raise ValueError('Snap tabs need sufficient bending length and width.')
    if SNAP_NOSE_RADIUS <= LIP_FIT_CLEARANCE + 0.15:
        raise ValueError('Snap nose must reach into the box-side catch window.')
    if SNAP_NOSE_ABOVE_TIP <= SNAP_NOSE_RADIUS:
        raise ValueError('Snap nose would extend below the lip.')
    if SNAP_TAB_Y - SNAP_TAB_WIDTH / 2 - SNAP_ISOLATION_GAP < 5 or \
            SNAP_TAB_Y + SNAP_TAB_WIDTH / 2 + SNAP_ISOLATION_GAP > PCB_H - 5:
        raise ValueError('Snap tabs are too close to a rounded case corner.')
    if USB_PORT_BOTTOM_Z < FLOOR + 1.0 or USB_PORT_BOTTOM_Z + USB_PORT_H >= BASE_HEIGHT:
        raise ValueError('USB opening must leave material above and below it.')
    if USB_LIP_RELIEF_EXTRA_W < 0:
        raise ValueError('Lid USB lip relief must not be narrower than box opening.')
    if USB_LIP_RELIEF_INNER_Y <= PCB_SIDE_CLEARANCE + LIP_FIT_CLEARANCE + LIP_THICKNESS:
        raise ValueError('Lid USB relief does not pass the inner front lip.')
    if USB_LIP_RELIEF_INNER_Y >= OLED_Y_MIN - OLED_WINDOW_MARGIN:
        raise ValueError('Lid USB relief would overlap the OLED window.')
    if BUTTON_SLOT_Z - BUTTON_SLOT_RADIUS < FLOOR + 1.0:
        raise ValueError('Button opening is too close to the floor.')
    if ADD_CORE_RGB_VIEW_HOLE and (
            CORE_RGB_X - CORE_RGB_VIEW_DIA / 2 <= 0 or
            CORE_RGB_X + CORE_RGB_VIEW_DIA / 2 >= PCB_W or
            CORE_RGB_Y - CORE_RGB_VIEW_DIA / 2 <= 0 or
            CORE_RGB_Y + CORE_RGB_VIEW_DIA / 2 >= PCB_H):
        raise ValueError('Core RGB viewing hole must lie inside PCB outline.')


def run(context):
    ui = None
    try:
        _validate()
        app = adsk.core.Application.get()
        ui = app.userInterface
        doc = app.documents.add(adsk.core.DocumentTypes.FusionDesignDocumentType)
        design = adsk.fusion.Design.cast(doc.products.itemByProductType('DesignProductType'))
        design.designType = adsk.fusion.DesignTypes.DirectDesignType
        root = design.rootComponent
        brep = adsk.fusion.TemporaryBRepManager.get()

        def cm(mm):
            return mm / 10.0

        def point(x, y, z):
            return adsk.core.Point3D.create(cm(x), cm(y), cm(z))

        def box(x0, y0, z0, x1, y1, z1):
            if x1 <= x0 or y1 <= y0 or z1 <= z0:
                raise ValueError('Bad box bounds: {}'.format((x0, y0, z0, x1, y1, z1)))
            centre = point((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2)
            xdir = adsk.core.Vector3D.create(1, 0, 0)
            ydir = adsk.core.Vector3D.create(0, 1, 0)
            bounds = adsk.core.OrientedBoundingBox3D.create(
                centre, xdir, ydir, cm(x1 - x0), cm(y1 - y0), cm(z1 - z0))
            result = brep.createBox(bounds)
            if not result:
                raise RuntimeError('Fusion could not create a box.')
            return result

        def z_cylinder(x, y, z0, z1, radius):
            result = brep.createCylinderOrCone(
                point(x, y, z0), cm(radius), point(x, y, z1), cm(radius))
            if not result:
                raise RuntimeError('Fusion could not create a vertical cylinder.')
            return result

        def y_cylinder(x, y0, y1, z, radius):
            result = brep.createCylinderOrCone(
                point(x, y0, z), cm(radius), point(x, y1, z), cm(radius))
            if not result:
                raise RuntimeError('Fusion could not create a horizontal cylinder.')
            return result

        def x_cylinder(x0, x1, y, z, radius):
            result = brep.createCylinderOrCone(
                point(x0, y, z), cm(radius), point(x1, y, z), cm(radius))
            if not result:
                raise RuntimeError('Fusion could not create a side cylinder.')
            return result

        def combine(target, tool, operation, label):
            if not brep.booleanOperation(target, tool, operation):
                raise RuntimeError('Boolean operation failed: ' + label)

        union = adsk.fusion.BooleanTypes.UnionBooleanType
        subtract = adsk.fusion.BooleanTypes.DifferenceBooleanType

        def rounded_prism(x0, y0, z0, x1, y1, z1, radius):
            """Rounded XY outline with straight vertical walls (one solid body)."""
            if radius <= 0:
                return box(x0, y0, z0, x1, y1, z1)
            if 2 * radius >= min(x1 - x0, y1 - y0):
                raise ValueError('Corner radius is too large.')
            solid = box(x0 + radius, y0, z0, x1 - radius, y1, z1)
            combine(solid, box(x0, y0 + radius, z0,
                               x1, y1 - radius, z1), union, 'round centre')
            for x in (x0 + radius, x1 - radius):
                for y in (y0 + radius, y1 - radius):
                    combine(solid, z_cylinder(x, y, z0, z1, radius),
                            union, 'round corner')
            return solid

        xmin = -PCB_SIDE_CLEARANCE - WALL
        xmax = PCB_W + PCB_SIDE_CLEARANCE + WALL
        ymin = -PCB_SIDE_CLEARANCE - WALL
        ymax = PCB_H + PCB_SIDE_CLEARANCE + WALL
        ix0 = -PCB_SIDE_CLEARANCE
        ix1 = PCB_W + PCB_SIDE_CLEARANCE
        iy0 = -PCB_SIDE_CLEARANCE
        iy1 = PCB_H + PCB_SIDE_CLEARANCE
        pcb_underside_z = FLOOR + PCB_UNDER_CLEARANCE

        # Bottom: first an outer solid, then the upper cavity and a smaller,
        # deeper cavity. Their difference leaves a full perimeter PCB shelf.
        base = rounded_prism(xmin, ymin, 0, xmax, ymax, BASE_HEIGHT,
                             OUTER_CORNER_RADIUS)
        combine(base, rounded_prism(ix0, iy0, pcb_underside_z,
                                    ix1, iy1, BASE_HEIGHT + 0.5,
                                    max(0.6, OUTER_CORNER_RADIUS - WALL)),
                subtract, 'upper PCB cavity')
        combine(base, box(PCB_LEDGE_OVERLAP, PCB_LEDGE_OVERLAP, FLOOR,
                          PCB_W - PCB_LEDGE_OVERLAP,
                          PCB_H - PCB_LEDGE_OVERLAP,
                          pcb_underside_z + 0.2),
                subtract, 'under-PCB pin clearance')

        # Front button opening: a wide, round-ended slot in the BOX, not lid.
        # It gives a finger enough room to reach all three upward-facing keys.
        cutter_y0 = ymin - 1.0
        cutter_y1 = iy0 + 0.5
        combine(base, box(BUTTON_X[0], cutter_y0,
                          BUTTON_SLOT_Z - BUTTON_SLOT_RADIUS,
                          BUTTON_X[-1], cutter_y1,
                          BUTTON_SLOT_Z + BUTTON_SLOT_RADIUS),
                subtract, 'button access centre')
        for x in (BUTTON_X[0], BUTTON_X[-1]):
            combine(base, y_cylinder(x, cutter_y0, cutter_y1,
                                     BUTTON_SLOT_Z, BUTTON_SLOT_RADIUS),
                    subtract, 'button access rounded end')

        # Keep the Type-C opening enclosed by the original 2.5 mm top bridge.
        combine(base, box(USB_X - USB_PORT_W / 2, cutter_y0,
                          USB_PORT_BOTTOM_Z,
                          USB_X + USB_PORT_W / 2, cutter_y1,
                          USB_PORT_BOTTOM_Z + USB_PORT_H),
                subtract, 'USB-C box opening')

        # Catch windows in the left and right box walls. A small tool can be
        # inserted through each window to press its lid tab inward for release.
        snap_nose_z = BASE_HEIGHT - LIP_DEPTH + SNAP_NOSE_ABOVE_TIP
        snap_window_z0 = snap_nose_z - SNAP_NOSE_RADIUS - SNAP_WINDOW_BOTTOM_GAP
        snap_window_z1 = snap_nose_z + SNAP_WINDOW_TOP_GAP
        snap_window_y0 = SNAP_TAB_Y - SNAP_TAB_WIDTH / 2 - 1.0
        snap_window_y1 = SNAP_TAB_Y + SNAP_TAB_WIDTH / 2 + 1.0
        for side_x0, side_x1 in ((xmin - 0.5, ix0 + 0.5),
                                  (ix1 - 0.5, xmax + 0.5)):
            combine(base, box(side_x0, snap_window_y0, snap_window_z0,
                              side_x1, snap_window_y1, snap_window_z1),
                    subtract, 'side snap catch and release window')

        # Lid plate and friction-fit inner rim. A 0.2 mm overlap makes the
        # union robust while leaving the specified insertion depth below it.
        lid_z0 = BASE_HEIGHT
        lid_z1 = BASE_HEIGHT + LID_THICKNESS
        lid = rounded_prism(xmin, ymin, lid_z0, xmax, ymax, lid_z1,
                            OUTER_CORNER_RADIUS)
        lip_x0 = ix0 + LIP_FIT_CLEARANCE
        lip_x1 = ix1 - LIP_FIT_CLEARANCE
        lip_y0 = iy0 + LIP_FIT_CLEARANCE
        lip_y1 = iy1 - LIP_FIT_CLEARANCE
        lip_z0 = BASE_HEIGHT - LIP_DEPTH
        lip = rounded_prism(lip_x0, lip_y0, lip_z0,
                            lip_x1, lip_y1, lid_z0 + 0.2,
                            max(0.5, OUTER_CORNER_RADIUS - WALL - LIP_FIT_CLEARANCE))
        combine(lip, box(lip_x0 + LIP_THICKNESS,
                         lip_y0 + LIP_THICKNESS, lip_z0 - 0.1,
                         lip_x1 - LIP_THICKNESS,
                         lip_y1 - LIP_THICKNESS, lid_z0 + 0.3),
                subtract, 'hollow lid rim')
        combine(lid, lip, union, 'attach lid rim')

        # Separate a segment of each X-side lip with two vertical slots. The
        # remaining length bends inward when the rounded lead-in is pushed past
        # the box rim. Each nose has a flat upper shoulder for positive capture.
        slot_top_z = lid_z0 - SNAP_ROOT_REMAIN
        tab_y0 = SNAP_TAB_Y - SNAP_TAB_WIDTH / 2
        tab_y1 = SNAP_TAB_Y + SNAP_TAB_WIDTH / 2
        side_strips = ((lip_x0, lip_x0 + LIP_THICKNESS, lip_x0),
                       (lip_x1 - LIP_THICKNESS, lip_x1, lip_x1))
        for strip_x0, strip_x1, nose_x in side_strips:
            for slot_y0, slot_y1 in ((tab_y0 - SNAP_ISOLATION_GAP, tab_y0),
                                      (tab_y1, tab_y1 + SNAP_ISOLATION_GAP)):
                combine(lid, box(strip_x0 - 0.2, slot_y0, lip_z0 - 0.2,
                                 strip_x1 + 0.2, slot_y1, slot_top_z),
                        subtract, 'snap-tab isolation slot')
                # A round slot end reduces the sharp corner at the flex root.
                combine(lid, x_cylinder(strip_x0 - 0.2, strip_x1 + 0.2,
                                        (slot_y0 + slot_y1) / 2,
                                        slot_top_z, SNAP_ISOLATION_GAP / 2),
                        subtract, 'snap-tab slot root relief')

            nose = y_cylinder(nose_x, tab_y0 + 1.0, tab_y1 - 1.0,
                              snap_nose_z, SNAP_NOSE_RADIUS)
            combine(nose, box(nose_x - SNAP_NOSE_RADIUS - 0.1,
                              tab_y0 + 0.9, snap_nose_z,
                              nose_x + SNAP_NOSE_RADIUS + 0.1,
                              tab_y1 - 0.9, snap_nose_z + SNAP_NOSE_RADIUS + 0.1),
                    subtract, 'flat snap shoulder')
            combine(lid, nose, union, 'attach snap hook')

        # Relieve ONLY the downward inner lip over the Type-C connector. The
        # lid's full-thickness top and outer front edge remain continuous.
        # The lip overlaps the plate by 0.2 mm for union, so remove 0.3 mm
        # from the underside to avoid leaving a small rib at this joint.
        usb_lip_relief_w = USB_PORT_W + USB_LIP_RELIEF_EXTRA_W
        combine(lid, box(USB_X - usb_lip_relief_w / 2, lip_y0 - 0.5,
                         lip_z0 - 0.5,
                         USB_X + usb_lip_relief_w / 2,
                         USB_LIP_RELIEF_INNER_Y, lid_z0 + 0.3),
                subtract, 'USB-C downward lid lip relief')

        # Full OLED-module opening; avoids touching its glass and PCB even when
        # the supplied 4-pin male header or solder height differs slightly.
        combine(lid, box(OLED_X_MIN - OLED_WINDOW_MARGIN,
                         OLED_Y_MIN - OLED_WINDOW_MARGIN, lid_z0 - 0.1,
                         OLED_X_MAX + OLED_WINDOW_MARGIN,
                         OLED_Y_MAX + OLED_WINDOW_MARGIN, lid_z1 + 0.1),
                subtract, 'OLED through-window')

        if ADD_LED_VIEW_HOLES:
            for i, x in enumerate(LED_X, start=1):
                combine(lid, z_cylinder(x, LED_Y,
                                        lid_z0 - 0.1, lid_z1 + 0.1,
                                        LED_VIEW_DIA / 2),
                        subtract, 'LED {} sight hole'.format(i))

        if ADD_CORE_RGB_VIEW_HOLE:
            combine(lid, z_cylinder(CORE_RGB_X, CORE_RGB_Y,
                                    lid_z0 - 0.1, lid_z1 + 0.1,
                                    CORE_RGB_VIEW_DIA / 2),
                    subtract, 'core-board RGB LED sight hole')

        identity = adsk.core.Matrix3D.create()
        bottom_occ = root.occurrences.addNewComponent(identity)
        bottom_occ.component.name = '01_Bottom_Box'
        bottom_body = bottom_occ.component.bRepBodies.add(base)
        if not bottom_body:
            raise RuntimeError('Could not persist the bottom enclosure.')
        bottom_body.name = 'Bottom box with PCB shelf, buttons and USB opening'

        lid_occ = root.occurrences.addNewComponent(adsk.core.Matrix3D.create())
        lid_occ.component.name = '02_Top_Lid'
        lid_body = lid_occ.component.bRepBodies.add(lid)
        if not lid_body:
            raise RuntimeError('Could not persist the lid.')
        lid_body.name = 'Lid with OLED/RGB windows and two releasable snap hooks'

        viewport = app.activeViewport
        if viewport:
            camera = viewport.camera
            camera.isFitView = True
            viewport.camera = camera

        ui.messageBox(
            'ESP32 enclosure generated as two components.\n\n'
            'Outside: {:.1f} x {:.1f} x {:.1f} mm\n'
            'PCB fit allowance: {:.2f} mm per side.\n'
            'PCB shelf Z: {:.1f} mm; estimated PCB top Z: {:.1f} mm.\n\n'
            'USB box opening X: {:.1f}..{:.1f}, Z: {:.1f}..{:.1f} mm.\n'
            'USB lid inner-lip relief X: {:.1f}..{:.1f}, into Y={:.1f} mm; top intact.\n'
            'Core RGB: ({:.1f}, {:.1f}) mm.\n'
            'Check USB and OLED heights with the assembled hardware before final printing.\n'
            'Release both side catches through their windows before lifting lid.\n'
            'Export each component as a separate mesh/STL.'.format(
                xmax - xmin, ymax - ymin, lid_z1,
                PCB_SIDE_CLEARANCE,
                pcb_underside_z, pcb_underside_z + PCB_THICKNESS,
                USB_X - USB_PORT_W / 2, USB_X + USB_PORT_W / 2,
                USB_PORT_BOTTOM_Z, USB_PORT_BOTTOM_Z + USB_PORT_H,
                USB_X - usb_lip_relief_w / 2,
                USB_X + usb_lip_relief_w / 2,
                USB_LIP_RELIEF_INNER_Y,
                CORE_RGB_X, CORE_RGB_Y),
            'ESP32 base enclosure')
    except Exception:
        message = traceback.format_exc()
        if ui:
            ui.messageBox(message, 'Enclosure script error')
        else:
            print(message)


def stop(context):
    pass
