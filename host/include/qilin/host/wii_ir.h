// Wii Remote report 0x37, basic IR format: two dots packed into each five bytes.
// Shared with the SDL Wii driver patch and its packet tests.
//
// The camera counts its rows from the bottom of its picture up. What reads these dots (the console's
// WPAD, and KPAD after it) has y going down, so WPAD hands each on as 767 less the camera's. Its
// columns are as they come. Handed on as the camera has it, y moved the pointer down as the remote
// pointed up.
#ifndef QILIN_HOST_WII_IR_H
#define QILIN_HOST_WII_IR_H

typedef struct QilinWiiIrDot {
    unsigned x, y; // to the right and down, as WPAD gives them
    int visible;
} QilinWiiIrDot;

static inline void qilin_wii_ir_decode(const unsigned char* data, QilinWiiIrDot dots[4]) {
    unsigned pair;
    for (pair = 0; pair < 2; ++pair) {
        const unsigned char* p = data + pair * 5;
        QilinWiiIrDot* a = dots + pair * 2;
        QilinWiiIrDot* b = a + 1;
        a->x = p[0] | ((p[2] & 0x30u) << 4);
        a->y = p[1] | ((p[2] & 0xC0u) << 2);
        b->x = p[3] | ((p[2] & 0x03u) << 8);
        b->y = p[4] | ((p[2] & 0x0Cu) << 6);
        a->visible = a->y < 768;
        b->visible = b->y < 768;
        a->y = a->visible ? 767 - a->y : 0;
        b->y = b->visible ? 767 - b->y : 0;
    }
}
#endif
