package io.github.qilin1066.wiisportswiiplay;

import java.util.HashMap;
import java.util.Map;

// Geometry and multi-pointer input without Android dependencies: the same
// implementation is exercised by the desktop JVM tests (tools/tests/android).
// The overlay is the Wii Remote as the desktop game plays it: its buttons,
// the Nunchuk's stick (without a Nunchuk, the remote's own steering or angle
// where the game is played that way, else its cross pad), C and Z, and the
// desktop's motion controls: the Swing pad (drag the way to swing, let go to
// strike), the Tilt pad (twist and tilt while held), and thrust, flick,
// shake, sideways and recentre. A touch anywhere else is the pointer (SDL's
// mouse), which presses A as well unless Tap is switched to aim.
final class TouchLayout {
    // The Wii Remote's controls, as rp/src/touch.hpp numbers them.
    static final int A = 1, B = 1 << 1, ONE = 1 << 2, TWO = 1 << 3, PLUS = 1 << 4, MINUS = 1 << 5, HOME = 1 << 6,
        C = 1 << 7, Z = 1 << 8, SWING_LEFT = 1 << 9, SWING_RIGHT = 1 << 10, SWING_UP = 1 << 11, SWING_DOWN = 1 << 12,
        THRUST = 1 << 13, NUNCHUK_THRUST = 1 << 14, FLICK = 1 << 15, SHAKE = 1 << 16, TWIST_LEFT = 1 << 17,
        TWIST_RIGHT = 1 << 18, TILT_FORWARD = 1 << 19, TILT_BACK = 1 << 20, SIDEWAYS = 1 << 21, RECENTRE = 1 << 22;
    // Areas that aren't one control: the stick, the two motion pads, and Tap (the overlay's own setting).
    static final int STICK = -1, SWING = -2, TILT = -3, TAP = -4, EXTRA = -6;
    // How far from a pad's middle a finger has to go: a third of its radius.
    static final float PAD_DEAD = 0.35f;
    static final class Button {
        final String label;
        final int code;
        float x, y;
        final float radius;
        final boolean nunchuk;  // only there with a Nunchuk
        Button(String label, int code, float x, float y, float radius, boolean nunchuk) {
            this.label = label; this.code = code; this.x = x; this.y = y; this.radius = radius; this.nunchuk = nunchuk;
        }
        boolean contains(float px, float py) { return (px-x)*(px-x)+(py-y)*(py-y) <= radius*radius; }
    }
    private static final class Pointer {
        final Button button;
        float x, y;
        int latched;  // the Swing pad: the swing chosen, held until the finger lifts
        Pointer(Button button, float x, float y) { this.button = button; this.x = x; this.y = y; }
    }
    // A window narrower than the controls' usual size asks for (split screen, a window upright): the same scale made
    // them half a thumb wide. Android advises 48 dp for one, so there they keep that and stand closer together.
    private static final float NARROW = .7f;
    final float scale;
    private final float areaLeft, areaTop, areaWidth, areaHeight, density;
    final Button stick, swing, tilt, tap;
    final Button[] buttons;
    // In a narrow window: the button that brings the small ones (null elsewhere), which of them it shows now
    // (0: none; 1: the motions) and which each belongs to.
    final Button extra;
    int page;
    private static final int PAGES = 1;
    private final Map<Button, Integer> tucked = new HashMap<>();
    private final Map<Integer, Pointer> pointers = new HashMap<>();
    boolean menu, enabled, nunchuk, analog, steer, tapA = true;
    int held, stickX, stickY;
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom) {
        this(width, height, density, left, top, right, bottom, 1);
    }
    // `size`: the player's own, times the usual; never larger than the screen holds.
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom, float size) {
        this.density = density;
        areaLeft = left;
        areaTop = top;
        areaWidth = width - left - right;
        areaHeight = height - top - bottom;
        float w = width-left-right, h = height-top-bottom, edge = height-bottom, end = width-right, middle = left+w/2;
        float fit = Math.min(w/800, h/420);
        boolean narrow = fit > 0 && fit < NARROW*density;
        // (Narrow: a dp, times the player's size, as far as 340 by 340 of them fit.)
        float u = Math.min(density*size, Math.min(w/340, h/340));
        float s = scale = narrow ? .76f*u : Math.min(fit, Math.min(density*1.1f, fit)*size), row = top+32*(narrow ? u : s);
        if (narrow) {
            // Each in dp from its corner. The small ones in rows from the top; those of less use, which don't all fit, only once More is tapped.
            stick = new Button("", STICK, left+64*u, edge-64*u, 56*u, false);
            swing = new Button("Swing", SWING, end-108*u, edge-98*u, 34*u, false);
            tilt = new Button("Tilt", TILT, end-44*u, top+112*u, 34*u, false);
            tap = new Button("", TAP, left+30*u, top+136*u, 24*u, false);
            extra = new Button("More", EXTRA, left+30*u, row, 24*u, false);
            buttons = new Button[] {
                new Button("A", A, end-42*u, edge-60*u, 30*u, false),
                new Button("B", B, end-42*u, edge-124*u, 26*u, false),
                new Button("2", TWO, end-108*u, edge-34*u, 24*u, false),
                new Button("1", ONE, end-162*u, edge-34*u, 24*u, false),
                new Button("−", MINUS, left+82*u, row, 24*u, false),
                new Button("Home", HOME, left+134*u, row, 24*u, false),
                new Button("+", PLUS, left+186*u, row, 24*u, false),
                new Button("C", C, left+30*u, edge-150*u, 24*u, true),
                new Button("Z", Z, left+82*u, edge-150*u, 24*u, true),
                new Button("Thrust", THRUST, left+30*u, top+84*u, 24*u, false),
                new Button("Flick", FLICK, left+82*u, top+84*u, 24*u, false),
                new Button("Shake", SHAKE, left+134*u, top+84*u, 24*u, false),
                new Button("Sideways", SIDEWAYS, left+186*u, top+84*u, 24*u, false),
                new Button("Recentre", RECENTRE, left+82*u, top+136*u, 24*u, false),
                new Button("Thrust", NUNCHUK_THRUST, left+134*u, top+136*u, 24*u, true)
            };
            tucked.put(tilt, 1); tucked.put(tap, 1);
            for (Button b : buttons) if ((b.code & (THRUST|FLICK|SHAKE|SIDEWAYS|RECENTRE|NUNCHUK_THRUST)) != 0) tucked.put(b, 1);
        } else {
            extra = null;
            stick = new Button("", STICK, left+96*s, edge-104*s, 74*s, false);
            tilt = new Button("Tilt", TILT, left+96*s, edge-252*s, 46*s, false);
            swing = new Button("Swing", SWING, end-184*s, edge-160*s, 46*s, false);
            tap = new Button("", TAP, left+36*s, row, 26*s, false);
            buttons = new Button[] {
                new Button("A", A, end-74*s, edge-84*s, 44*s, false),
                new Button("B", B, end-74*s, edge-196*s, 34*s, false),
                new Button("2", TWO, end-176*s, edge-46*s, 28*s, false),
                new Button("1", ONE, end-240*s, edge-46*s, 28*s, false),
                new Button("−", MINUS, middle-62*s, row, 24*s, false),
                new Button("Home", HOME, middle, row, 24*s, false),
                new Button("+", PLUS, middle+62*s, row, 24*s, false),
                new Button("Thrust", THRUST, left+96*s, row, 26*s, false),
                new Button("Flick", FLICK, left+156*s, row, 26*s, false),
                new Button("Shake", SHAKE, left+216*s, row, 26*s, false),
                new Button("Sideways", SIDEWAYS, left+276*s, row, 26*s, false),
                new Button("Recentre", RECENTRE, left+36*s, row+60*s, 26*s, false),
                new Button("C", C, left+214*s, edge-150*s, 24*s, true),
                new Button("Z", Z, left+214*s, edge-86*s, 24*s, true),
                new Button("Thrust", NUNCHUK_THRUST, left+272*s, edge-118*s, 24*s, true)
            };
        }
    }
    // Whether a button is there now: C, Z and the Nunchuk's thrust only with a Nunchuk, a tucked one when More shows it.
    boolean shown(Button b) { return (!b.nunchuk || nunchuk) && (!tucked.containsKey(b) || tucked.get(b) == page); }
    String extraLabel() { return page < PAGES ? "More" : "Less"; }
    // Store each centre relative to the usable screen, independent of density and orientation.
    Button[] movableButtons() {
        Button[] fixed = {stick, swing, tilt, tap};
        Button[] all = java.util.Arrays.copyOf(buttons, buttons.length + fixed.length);
        System.arraycopy(fixed, 0, all, buttons.length, fixed.length);
        return all;
    }

    private static String placeKey(Button button) { return Integer.toString(button.code); }

    void applyPlaces(String places) {
        if (places == null || places.isEmpty() || areaWidth <= 0 || areaHeight <= 0) return;
        Button[] controls = movableButtons();
        for (String item : places.split(";")) {
            int equals = item.indexOf('='), comma = item.indexOf(',', equals + 1);
            if (equals < 0 || comma < 0) continue;
            try {
                float x = Float.parseFloat(item.substring(equals + 1, comma));
                float y = Float.parseFloat(item.substring(comma + 1));
                if (!Float.isFinite(x) || !Float.isFinite(y) || x < 0 || y < 0 || x > 1 || y > 1) continue;
                String key = item.substring(0, equals);
                for (Button control : controls)
                    if (placeKey(control).equals(key)) moveButton(control, areaLeft + x * areaWidth, areaTop + y * areaHeight);
            } catch (NumberFormatException ignored) {
                // An unreadable position leaves the normal placement in use.
            }
        }
    }

    private static float inside(float coordinate, float start, float length, float radius) {
        if (length < radius * 2) return start + length / 2;
        return Math.max(start + radius, Math.min(start + length - radius, coordinate));
    }

    void moveButton(Button control, float x, float y) {
        control.x = inside(x, areaLeft, areaWidth, control.radius);
        control.y = inside(y, areaTop, areaHeight, control.radius);
        // Clear of the game's Settings button (GameActivity: 96 x 48 dp, 8 dp down and 12 dp in from the top right),
        // which lies over the controls and took their touches: beside it or under it, whichever is nearer.
        float r = control.radius + 1, beside = areaLeft + areaWidth - 108 * density - r, under = areaTop + 56 * density + r;
        if (control.x <= beside || control.y >= under) return;
        boolean left = beside - r >= areaLeft, down = under + r <= areaTop + areaHeight;
        if (left && (!down || control.x - beside <= under - control.y)) control.x = beside;
        else if (down) control.y = under;
    }

    String placesWith(String places, Button control) {
        if (areaWidth <= 0 || areaHeight <= 0) return places;
        String key = placeKey(control) + "=";
        StringBuilder updated = new StringBuilder();
        if (places != null)
            for (String item : places.split(";"))
                if (!item.isEmpty() && !item.startsWith(key)) updated.append(item).append(';');
        return updated.append(key).append((control.x - areaLeft) / areaWidth).append(',')
            .append((control.y - areaTop) / areaHeight).append(';').toString();
    }

    void mode(boolean enabled, boolean menu) {
        if (this.enabled != enabled || this.menu != menu) clear();
        this.enabled = enabled; this.menu = menu;
    }
    void nunchuk(boolean on) {
        if (nunchuk == on) return;
        nunchuk = on;
        if (!on) pointers.entrySet().removeIf(e -> e.getValue().button.nunchuk);
        sample();
    }
    // What the stick does without a Nunchuk, as the game says (rp/src/android_touch.cpp's ui_state: 4, the
    // stick turns or angles the remote itself; 8, it steers, the remote held sideways as in Charge!).
    void stickMode(boolean analog, boolean steer) { this.analog = analog; this.steer = analog && steer; }
    // The stick's label: none with a Nunchuk (it is the Nunchuk's stick), Steer or Angle where it moves
    // the remote itself (it was drawn as the cross pad there, which it no longer is), else D-pad.
    String stickLabel() { return nunchuk ? "" : analog ? (steer ? "Steer" : "Angle") : "D-pad"; }
    // Whether a finger holds any control (one in a pad's middle holds nothing yet, but is still there).
    boolean holding() { return !pointers.isEmpty(); }
    private boolean free(Button area) { return pointers.values().stream().noneMatch(p -> p.button == area); }
    boolean down(int id, float x, float y) {
        Button found = null;
        boolean onHeldPad = false;
        if (enabled && !menu) {
            for (Button area : new Button[] { stick, swing, tilt }) {
                if (!shown(area)) continue;
                if (area.contains(x,y) && free(area)) found = area;
                else if (area.contains(x,y)) onHeldPad = true;
            }
            if (shown(tap) && tap.contains(x,y)) found = tap;
            if (extra != null && extra.contains(x,y)) found = extra;
            for (Button b : buttons) if (shown(b) && b.contains(x,y)) found = b;
        }
        // A second finger on a pad another finger holds: taken and ignored (passed on, it pointed and,
        // with Tap: A, pressed A).
        if (found == null) return onHeldPad;
        if (found == tap) tapA = !tapA;
        if (found == extra) {
            page = page < PAGES ? page+1 : 0;
            pointers.values().removeIf(p -> !shown(p.button));  // (a finger on one that went)
        }
        pointers.put(id,new Pointer(found,x,y)); sample(); return true;
    }
    void move(int id, float x, float y) {
        Pointer p = pointers.get(id);
        if (p != null) { p.x=x; p.y=y; sample(); }
    }
    void up(int id) {
        pointers.remove(id);
        sample();
    }
    void clear() { pointers.clear(); held=stickX=stickY=0; }
    private void sample() {
        held=stickX=stickY=0;
        for (Pointer p : pointers.values()) {
            Button b = p.button;
            float x=(p.x-b.x)/b.radius, y=(b.y-p.y)/b.radius;
            if (b == stick) {
                float length=(float)Math.sqrt(x*x+y*y), divisor=Math.max(1,length);
                stickX=Math.round(x/divisor*100); stickY=Math.round(y/divisor*100);
            } else if (b == swing) {
                if (x*x+y*y >= PAD_DEAD*PAD_DEAD)
                    p.latched = Math.abs(x) >= Math.abs(y) ? (x < 0 ? SWING_LEFT : SWING_RIGHT) : (y < 0 ? SWING_DOWN : SWING_UP);
                held |= p.latched;
            } else if (b == tilt) {
                if (x <= -PAD_DEAD) held |= TWIST_LEFT;
                else if (x >= PAD_DEAD) held |= TWIST_RIGHT;
                if (y >= PAD_DEAD) held |= TILT_BACK;
                else if (y <= -PAD_DEAD) held |= TILT_FORWARD;
            } else if (b.code > 0 && b.contains(p.x,p.y)) held |= b.code;
        }
    }
}
