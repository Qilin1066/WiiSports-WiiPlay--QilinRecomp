package io.github.qilin1066.wiisportswiiplay;

public final class TouchLayoutTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static TouchLayout.Button button(TouchLayout l, int code) {
        for (TouchLayout.Button b : l.buttons) if (b.code == code) return b;
        throw new AssertionError("missing button " + code);
    }
    static TouchLayout.Button[] areas(TouchLayout l) {
        TouchLayout.Button[] all = new TouchLayout.Button[l.buttons.length + 4];
        System.arraycopy(l.buttons, 0, all, 0, l.buttons.length);
        all[l.buttons.length] = l.stick; all[l.buttons.length+1] = l.swing; all[l.buttons.length+2] = l.tilt; all[l.buttons.length+3] = l.tap;
        return all;
    }
    public static void main(String[] args) {
        TouchLayout custom = new TouchLayout(1920, 1080, 3, 40, 0, 0, 24);
        TouchLayout.Button movable = custom.stick;
        float oldX = movable.x;
        custom.applyPlaces("malformed=NaN,0.2;");
        check(movable.x == oldX, "invalid saved positions leave the usual place");
        custom.moveButton(movable, 960, 480);
        String savedPosition = custom.placesWith(null, movable);
        TouchLayout restored = new TouchLayout(1920, 1080, 3, 40, 0, 0, 24);
        restored.applyPlaces(savedPosition);
        check(Math.abs(restored.stick.x - 960) < .01f && Math.abs(restored.stick.y - 480) < .01f,
            "saved positions use the same layout as gameplay");
        restored.moveButton(restored.stick, -50, -50);
        check(restored.stick.x - restored.stick.radius >= 39.99f && restored.stick.y - restored.stick.radius >= -.01f,
            "moved controls stay inside display insets");
        // The Settings button lies over the top right corner (96 x 48 dp, 8 and 12 dp in): a control put there took no touches.
        for (float[] at : new float[][] {{1920,0},{1700,0},{1920,200},{1560,100}}) {
            restored.moveButton(restored.stick, at[0], at[1]);
            check(restored.stick.x + restored.stick.radius < 1920-108*3 || restored.stick.y - restored.stick.radius > 56*3,
                "a moved control stays clear of Settings");
            check(restored.stick.x + restored.stick.radius <= 1920 && restored.stick.y + restored.stick.radius <= 1080-24, "and inside");
        }

        TouchLayout l=new TouchLayout(1920,1080,3,40,0,0,24);
        l.mode(true,false);
        TouchLayout.Button a=button(l,TouchLayout.A), b=button(l,TouchLayout.B), one=button(l,TouchLayout.ONE), two=button(l,TouchLayout.TWO);
        for (int code : new int[] { TouchLayout.PLUS, TouchLayout.MINUS, TouchLayout.HOME, TouchLayout.THRUST, TouchLayout.FLICK,
                                    TouchLayout.SHAKE, TouchLayout.SIDEWAYS, TouchLayout.RECENTRE, TouchLayout.C, TouchLayout.Z,
                                    TouchLayout.NUNCHUK_THRUST })
            check(button(l,code) != null, "every remote button and motion shortcut has a button");
        check(l.down(10,l.stick.x,l.stick.y),"first finger captures the stick");
        l.move(10,l.stick.x+l.stick.radius*2,l.stick.y);
        check(l.stickX == 100 && l.stickY == 0,"dragging beyond the stick clamps its range");
        check(l.down(21,b.x,b.y) && l.down(37,one.x,one.y),"other fingers can hold B and 1 together");
        check(l.held == (TouchLayout.B|TouchLayout.ONE) && l.stickX == 100,"stick and buttons coexist");
        l.down(99,a.x,a.y);
        check(l.held == (TouchLayout.A|TouchLayout.B|TouchLayout.ONE),"A with the others");
        l.up(99); check(l.held == (TouchLayout.B|TouchLayout.ONE),"releasing A preserves the other fingers");
        l.up(21); check(l.held == TouchLayout.ONE && l.stickX == 100,"releasing B preserves the other fingers");
        l.down(60,two.x,two.y); check(l.held == (TouchLayout.ONE|TouchLayout.TWO),"2 can be held with 1");
        l.move(60,two.x,two.y-two.radius*3); check(l.held == TouchLayout.ONE,"dragging off a button releases it");
        l.move(60,two.x,two.y); check(l.held == (TouchLayout.ONE|TouchLayout.TWO),"dragging back onto a held button restores it");
        l.up(60); l.up(37); l.up(10);
        check(l.held == 0 && l.stickX == 0,"every finger lifted, nothing is held");

        // Swing: drag the way to swing, held (drawn back) until the finger lifts (struck).
        check(l.down(5,l.swing.x,l.swing.y) && l.held == 0,"a finger in Swing's middle swings nowhere yet");
        l.move(5,l.swing.x+l.swing.radius*.8f,l.swing.y+l.swing.radius*.1f);
        check(l.held == TouchLayout.SWING_RIGHT,"dragged right, a right swing is drawn back");
        l.move(5,l.swing.x,l.swing.y);
        check(l.held == TouchLayout.SWING_RIGHT,"back in the middle, the swing is still drawn back");
        l.move(5,l.swing.x,l.swing.y-l.swing.radius*.9f);
        check(l.held == TouchLayout.SWING_UP,"dragged up instead, it becomes an upward swing");
        l.up(5); check(l.held == 0,"letting go strikes (the swing is no longer held)");
        // Tilt: twist and tilt while held, both at once on a diagonal.
        l.down(6,l.tilt.x-l.tilt.radius*.7f,l.tilt.y-l.tilt.radius*.7f);
        check(l.held == (TouchLayout.TWIST_LEFT|TouchLayout.TILT_BACK),"up and left: twisted left and tilted back");
        l.move(6,l.tilt.x+l.tilt.radius*.6f,l.tilt.y+l.tilt.radius*.1f);
        check(l.held == TouchLayout.TWIST_RIGHT,"right: twisted right only");
        l.move(6,l.tilt.x,l.tilt.y+l.tilt.radius*.8f);
        check(l.held == TouchLayout.TILT_FORWARD,"down: tilted forward");
        l.up(6);
        // The player's own size: smaller as asked, never larger than the screen holds.
        TouchLayout small=new TouchLayout(1920,1080,2,0,0,0,0,.5f), usual=new TouchLayout(1920,1080,2,0,0,0,0),
            large=new TouchLayout(1920,1080,2,0,0,0,0,1.5f);
        check(Math.abs(small.scale-usual.scale*.5f) < .001f && small.stick.radius < usual.stick.radius,"half the size");
        check(large.scale > usual.scale && large.scale <= 1920f/800,"larger, within the screen");
        // The Nunchuk's buttons only with one.
        TouchLayout.Button c=button(l,TouchLayout.C);
        check(!l.down(7,c.x,c.y) && l.held == 0,"without a Nunchuk, C isn't there (a touch there is the pointer)");
        l.nunchuk(true);
        check(l.down(7,c.x,c.y) && l.held == TouchLayout.C,"with a Nunchuk, C is a button");
        l.nunchuk(false); check(l.held == 0,"a Nunchuk unplugged lets C go");
        // The stick's label follows what it does: the cross pad, the remote's angle or its steering, the Nunchuk's.
        check(l.stickLabel().equals("D-pad"),"without a Nunchuk the stick is the cross pad by default");
        l.stickMode(true,false); check(l.stickLabel().equals("Angle"),"a stick angling the remote is labelled Angle, not D-pad");
        l.stickMode(true,true); check(l.stickLabel().equals("Steer"),"a stick steering the remote held sideways is labelled Steer");
        l.stickMode(false,true); check(l.stickLabel().equals("D-pad"),"steering without the analogue stick is still the cross pad");
        l.stickMode(true,true); l.nunchuk(true); check(l.stickLabel().isEmpty(),"with a Nunchuk the stick is the Nunchuk's, unlabelled");
        l.nunchuk(false); l.stickMode(false,false);
        // Whether a finger is on the overlay at all (a controller then doesn't hide it), one in a pad's middle too.
        check(!l.holding(),"no finger, nothing held");
        l.down(12,l.swing.x,l.swing.y); check(l.holding() && l.held == 0,"a finger resting in Swing's middle is still holding the overlay");
        l.up(12); check(!l.holding(),"lifted, the overlay is free");
        // Tap: the overlay's own setting, never the game's input.
        boolean before=l.tapA;
        check(l.down(8,l.tap.x,l.tap.y) && l.tapA != before && l.held == 0,"Tap switches between A and aim, holding nothing");
        l.up(8); l.down(9,l.tap.x,l.tap.y); l.up(9);
        check(l.tapA == before,"Tap switches back");
        // The pointer: anywhere else goes through to SDL.
        check(!l.down(11,960,500),"the picture's middle is the pointer's");
        l.mode(true,true); check(l.held == 0 && l.stickX == 0,"opening settings releases every finger");
        check(!l.down(1,a.x,a.y),"the overlay does not intercept settings taps at the A position");
        check(!l.down(3,l.stick.x,l.stick.y),"the stick area is transparent to settings too");
        l.mode(false,false);
        check(!l.down(4,b.x,b.y),"launcher toggle disables the hit areas");
        l.clear(); check(l.held == 0 && l.stickX == 0 && l.stickY == 0,"cancel/background cannot leave held input");
        for (int[] size : new int[][] {{1280,720,2},{1920,1080,3},{2560,1600,2},{800,480,1},{2400,1080,3},{1024,600,1}}) {
            l=new TouchLayout(size[0],size[1],size[2],32,16,24,16);
            l.nunchuk(true);
            TouchLayout.Button[] all=areas(l);
            for (TouchLayout.Button x : all) {
                check(x.x-x.radius >= 32 && x.x+x.radius <= size[0]-24 && x.y-x.radius >= 16 && x.y+x.radius <= size[1]-16,
                      "buttons stay in the safe area");
                for (TouchLayout.Button y : all) if (x != y)
                    check(Math.hypot(x.x-y.x,x.y-y.y) > x.radius+y.radius,"hit areas do not overlap: " + x.label + " " + y.label);
            }
            // The Settings button (96 x 48 dp at the top right, 8 and 12 dp in) stays clear too.
            float density=size[2], left=size[0]-24-(12+96)*density, bottom=16+(8+48)*density;
            for (TouchLayout.Button x : all)
                check(x.x+x.radius < left || x.y-x.radius > bottom,"controls stay clear of Settings: " + x.label);
            // And the picture's middle is left for the pointer.
            for (TouchLayout.Button x : all)
                check(!x.contains(size[0]/2f,size[1]/2f),"the middle of the screen is the pointer's");
            l.mode(true,false);
            l.down(1,l.stick.x,l.stick.y); l.move(1,l.stick.x+l.stick.radius,l.stick.y-l.stick.radius);
            check(l.stickX > 0 && l.stickY > 0 && Math.hypot(l.stickX,l.stickY) <= 101,"diagonal stick keeps a circular range");
        }
        // Half a screen and windows upright: every control a thumb wide (48 dp), apart, inside and clear of Settings.
        for (int[] window : new int[][] {{400,360},{360,800},{340,340},{420,700},{380,336},{500,420}}) for (float density : new float[] {1.5f,2,3.5f}) {
            l=new TouchLayout(window[0]*density,window[1]*density,density,0,0,0,0,1);
            l.mode(true,false);
            check(l.extra != null && l.page == 0 && !l.shown(l.tilt) && l.shown(l.swing),"the small ones wait behind More");
            l.nunchuk(true);
            java.util.Set<TouchLayout.Button> seen=new java.util.HashSet<>();
            for (int page=0; page <= 1; ++page) {
                for (TouchLayout.Button each : areas(l)) if (l.shown(each)) seen.add(each);
                check(l.page == page && l.down(50,l.extra.x,l.extra.y) && l.held == 0,"More goes on, holding nothing");
                l.up(50);
            }
            check(l.page == 0 && seen.size() == areas(l).length,"More reaches every control and puts them away again");
            for (int page=0; page <= 1; ++page) {
            TouchLayout.Button[] narrow=java.util.Arrays.copyOf(areas(l),areas(l).length+1);
            narrow[narrow.length-1]=l.extra;
            for (TouchLayout.Button spot : narrow) {
                if (!l.shown(spot)) continue;
                check(spot.radius*2 >= 47.4f*density,"a thumb wide in a narrow window: " + spot.label);
                check(spot.x-spot.radius >= 0 && spot.x+spot.radius <= window[0]*density && spot.y-spot.radius >= 0 && spot.y+spot.radius <= window[1]*density,"inside a narrow window: " + spot.label);
                check(spot.x+spot.radius < (window[0]-108)*density || spot.y-spot.radius > 56*density,"clear of Settings in a narrow window: " + spot.label);
                for (TouchLayout.Button other : narrow) if (spot != other && l.shown(other))
                    check(Math.hypot(spot.x-other.x,spot.y-other.y) > spot.radius+other.radius,"apart in a narrow window: " + spot.label + " " + other.label);
            }
            l.down(51,l.extra.x,l.extra.y); l.up(51);
            }
        }
        l=new TouchLayout(800,720,2,0,0,0,0,1);
        l.mode(true,false);
        l.down(50,l.extra.x,l.extra.y); l.up(50);
        l.down(51,l.tilt.x+l.tilt.radius*.8f,l.tilt.y);
        check(l.held == TouchLayout.TWIST_RIGHT,"Tilt works once More shows it");
        while (l.page != 0) { l.down(50,l.extra.x,l.extra.y); l.up(50); }
        check(l.held == 0,"put away, it lets go");
        check(new TouchLayout(1920,1080,3,0,0,0,0,1).extra == null,"the whole screen has no More");
        check(new TouchLayout(800,720,2,0,0,0,0,.6f).stick.radius < new TouchLayout(800,720,2,0,0,0,0,1).stick.radius,"the player's size counts in a narrow window too");
        System.out.println("Touch layout: " + checks + " checks passed");
    }
}
