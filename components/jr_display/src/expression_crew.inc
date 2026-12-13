/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Three original portraits for the round glass. The eye line is y=0.
 * Hair, skin and costume are cross-sections in flash. Each horizontal
 * slice needs two interpolations and a span, never a polygon buffer.
 */
#define EX_RGB(v) (uint16_t)((((v) >> 8) & 0xf800) | (((v) >> 5) & 0x7e0) | (((v) >> 3) & 31))

typedef struct { int16_t y, left, right; } ex_slice_t;
typedef struct {
    uint16_t sky, horizon, rim, ink, hair, sheen, glint;
    uint16_t skin, shadow, blush, iris, flare, lip;
} ex_paint_t;

static const ex_paint_t ex_paints[] = {
    /* Nova: ion blue, ice and laser rose. */
    {EX_RGB(0x201545), EX_RGB(0x682878), EX_RGB(0x45ffff), EX_RGB(0x100f30),
     EX_RGB(0x156aad), EX_RGB(0x22d5ef), EX_RGB(0xc6ffff),
     EX_RGB(0xffceb9), EX_RGB(0xdf7894), EX_RGB(0xec385f), EX_RGB(0x1771cc),
     EX_RGB(0x4effff), EX_RGB(0xd2256b)},
    /* Ruby: lacquer, cherries and champagne. */
    {EX_RGB(0x431435), EX_RGB(0xba343b), EX_RGB(0xffd585), EX_RGB(0x2e0d23),
     EX_RGB(0x742034), EX_RGB(0xca4230), EX_RGB(0xff9660),
     EX_RGB(0xffddb2), EX_RGB(0xec9073), EX_RGB(0xff392d), EX_RGB(0x316257),
     EX_RGB(0x86efbb), EX_RGB(0xc61132)},
    /* Vega: plum velvet and brass. */
    {EX_RGB(0x141533), EX_RGB(0x523085), EX_RGB(0xe193ff), EX_RGB(0x170d2c),
     EX_RGB(0x402568), EX_RGB(0x8341c4), EX_RGB(0xdf94ff),
     EX_RGB(0xd58060), EX_RGB(0x963b54), EX_RGB(0xff5134), EX_RGB(0xa24a16),
     EX_RGB(0xffd43b), EX_RGB(0x731537)}
};

static void ex_slices(const ex_row_t *r, int x, int side, const ex_slice_t *k, int n,
                      uint16_t ink)
{
    if (r->y < k[0].y || r->y >= k[n-1].y) return;
    while (r->y >= k[1].y) ++k;
    const int q = (2 * (r->y - k[0].y) + 1) * 128 / (k[1].y - k[0].y);
    int a = k[0].left * 256 + (k[1].left - k[0].left) * q;
    int b = k[0].right * 256 + (k[1].right - k[0].right) * q;
    ex_span(r, x + side * ((a + b + 256) >> 9), (b - a) >> 5, ink);
}
#define EX_CUT(path, side, color) ex_slices(r, x, side, path, sizeof(path)/sizeof(path[0]), color)

static void ex_crew_coif(const ex_row_t *r, int x, ex_style_t style, const ex_paint_t *c, int sway, bool caption)
{
    if (style == EX_VEGA) {
        for (int s = -1; s <= 1; s += 2) {
            int u = x + s * (caption ? 96 : 103), v = (caption ? -85 : -105) - s * sway;
            ex_oval(r, u, v, 58, 56, c->ink);
            ex_oval(r, u, v, 54, 53, c->sheen);
            ex_oval(r, u, v + 6, 53, 48, c->hair);
            ex_oval(r, u - 5, v + 10, 47, 44, c->ink);
            ex_v_bow(r, u-31, v-23, u+34, v-22, -19, 7, c->glint);
            ex_v_bow(r, u-37, v-2, u+40, v-4, -19, 3, c->sheen);
        }
    }
    ex_oval(r, x, -38, 130, 128, c->ink);
    ex_oval(r, x, -39, 126, 123, c->hair);
    ex_oval(r, x-6, -48, 111, 112, c->sheen);
    ex_oval(r, x+2, -35, 116, 111, c->hair);
    for (int s = -1; s <= 1; s += 2) {
        int u = x + s * 101;
        if (style == EX_RUBY) {
            for (int i = 0; i < 3; ++i) {
                int v = -36 + i * 46 + s * sway;
                int z = u + s * (i == 1 ? 6 : 0);
                ex_oval(r, z, v, 43, 43, c->ink);
                ex_oval(r, z, v, 39, 39, c->hair);
                ex_oval(r, z + 6*s, v - 4, 32, 31, c->sheen);
                ex_oval(r, z, v, 33, 33, c->hair);
                ex_oval(r, z - 5*s, v+7, 29, 27, c->ink);
            }
        } else if (style == EX_NOVA) {
            static const ex_slice_t bob[] = {
                {-90,75,111},{-53,61,133},{-15,55,140},{86,40,148},{108,63,112},{119,90,90}};
            static const ex_slice_t light[] = {
                {-88,105,105},{-49,112,130},{-10,119,135},{84,103,142},{99,112,119}};
            static const ex_slice_t streak[] = {{-42,128,128},{10,128,133},{79,117,119}};
            EX_CUT(bob, s, c->ink);
            EX_CUT(light, s, c->hair);
            EX_CUT(streak, s, c->sheen);
        } else {
            ex_oval(r, u, 4, 22, 58, c->ink);
        }
    }
}

/* Fringe goes over the forehead but under the jewellery and brows. */
static void ex_crew_fringe(const ex_row_t *r, int x, ex_style_t style, const ex_paint_t *c)
{
    static const ex_slice_t sweep[] = {
        {-152,-28,20},{-139,-72,60},{-111,-101,62},{-97,-112,58},
        {-78,-120,35},{-66,-119,11},{-51,-117,-28},{-42,-115,-66},
        {-27,-111,-88},{13,-98,-94}};
    static const ex_slice_t wave[] = {
        {-150,-32,17},{-140,-64,41},{-123,-87,44},{-108,-99,21},
        {-90,-109,-31},{-69,-114,-83},{-55,-115,-115}};
    static const ex_slice_t gloss[] = {
        {-132,-26,-26},{-124,-52,10},{-114,-68,12},{-106,-76,-26},{-96,-84,-84}};
    static const ex_slice_t part[] = {
        {-145,42,42},{-135,30,72},{-116,26,94},{-93,39,111},{-67,61,120},
        {-51,87,117},{-34,96,115},{17,99,99}};
    if (style == EX_VEGA) {
        for (int s = -1; s <= 1; s += 2) {
            static const ex_slice_t fringe[] = {
                {-150,-1,30},{-130,-1,76},{-94,-1,106},{-62,-1,118},{-55,-1,93},{-40,-1,0}};
            static const ex_slice_t stripe[] = {
                {-142,14,14},{-126,6,34},{-96,4,56},{-87,4,55},{-78,4,15},{-69,4,4}};
            static const ex_slice_t curl[] = {
                {-118,79,83},{-86,83,108},{-21,93,111},{34,91,99},{73,85,85}};
            EX_CUT(fringe, s, c->ink);
            EX_CUT(stripe, s, c->hair);
            EX_CUT(curl, s, c->ink);
            ex_v_bow(r,x+s*16,-125,x+s*67,-86,-9,5,c->sheen);
            ex_v_bow(r,x+s*37,-106,x+s*69,-86,-5,3,c->glint);
            ex_star(r,x+s*106,-84,24,EX_RGB(0xffb32e));
            ex_star(r,x+s*106,-84,13,EX_RGB(0xfffdd8));
            ex_star(r,x+s*124,-67,8,EX_RGB(0xffcf50));
        }
        return;
    }
    EX_CUT(part, 1, c->hair);
    EX_CUT(sweep, 1, c->hair);
    EX_CUT(wave, 1, c->sheen);
    EX_CUT(gloss, 1, c->glint);
    ex_v_bow(r, x-92,-75,x+10,-105,12,4,c->glint);
    ex_v_bow(r, x+54,-133,x+99,-87,-15,8,c->sheen);
    ex_v_bow(r, x+53,-121,x+98,-72,-7,4,c->glint);
    if (style == EX_RUBY) {
        ex_oval(r,x-13,-105,57,43,c->hair);
        ex_oval(r,x-17,-111,51,36,c->sheen);
        ex_oval(r,x-24,-107,46,31,c->hair);
        ex_oval(r,x-19,-104,34,22,c->sheen);
        ex_oval(r,x-15,-109,27,16,c->hair);
        ex_v_bow(r,x-56,-118,x+24,-121,-16,5,c->glint);
        ex_oval(r,x+65,-123,26,40,c->ink);
        ex_oval(r,x+65,-123,23,37,EX_RGB(0xff343f));
        ex_oval(r,x+108,-101,39,24,c->ink);
        ex_oval(r,x+108,-101,36,21,EX_RGB(0xfe2835));
        ex_oval(r,x+113,-96,26,12,EX_RGB(0xba0c32));
        ex_oval(r,x+67,-121,12,24,EX_RGB(0xba0c32));
        ex_v_bow(r,x+95,-112,x+131,-110,-4,4,EX_RGB(0xff9885));
        ex_oval(r,x+79,-98,18,18,c->ink);
        ex_oval(r,x+79,-98,15,15,EX_RGB(0xff3643));
        ex_oval(r,x+74,-103,6,5,EX_RGB(0xffb198));
    } else {
        ex_star(r,x+87,-90,32,EX_RGB(0xfb4dbc));
        ex_star(r,x+87,-90,23,0xffff);
        ex_star(r,x+111,-74,11,0xffff);
    }
}

/* The upper lid clips the iris during a blink. Eye shape, lash pitch,
 * brow height, pupil size and glance all change independently. */
static void ex_crew_eye(const ex_row_t *r, const ex_pose_t *p, const ex_paint_t *c,
                        int u, int side, int v)
{
    const ex_mood_t m = p->mood;
    const bool sharp = p->style == EX_VEGA;
    const bool ruby = p->style == EX_RUBY;
    const bool wide = m == EX_OOPS || m == EX_ALERT;
    const bool smile = m == EX_HAPPY || m == EX_LAUGHING;
    const bool wink = m == EX_WINK && side == 1 && (p->companion || p->beat > 48);
    const int lift = m == EX_CURIOUS || m == EX_THINKING || m == EX_WINK ?
                     10 * side : m == EX_PROUD ? -9 * side : 0;
    const int by = v - (wide ? 44 : sharp ? 29 : 35) - lift;
    const int arch = m == EX_WORKING || m == EX_ALERT ? 13 : m == EX_OOPS ? -12 : 2;
    ex_v_bow(r,u-side*25,by+arch,u+side*30,by-arch,sharp ? -5 : -10,5,c->ink);
    if (r->y < v-34 || r->y > v+41) return;
    if (m == EX_LOVE) {
        ex_v_heart(r,u,v,16+p->beat/120,side,c->ink);
        ex_v_heart(r,u,v,14+p->beat/120,side,EX_RGB(0xff1c59));
        ex_oval(r,u-14,v-15,6,5,0xffff);
        return;
    }
    int h = wide ? 27 : (sharp ? 16 : ruby ? 23 : 20);
    if (m == EX_THINKING || m == EX_WORKING || m == EX_PROUD || m == EX_SCANNING) h -= 7;
    if (m == EX_CURIOUS) h += 5 * side;
    h = (h * (256 - p->blink)) >> 8;
    const int y = v + (wink || smile ? 4 : 0);
    if (wink || smile || m == EX_SLEEPY || h < 4) {
        const int bend = wink || smile ? -13 : 10;
        ex_v_bow(r, u-side*28,y+3,u+side*32,y-2,bend,8,c->ink);
        ex_v_bow(r,u+side*11,y+bend*2/3,u+side*39,y-13,-1,4,c->ink);
        ex_v_bow(r,u+side*12,y+bend*2/3,u+side*39,y-4,2,3,c->ink);
        return;
    }
    const int w = ruby ? 26 : 29;
    ex_oval(r,u,v-1,w+3,h+3,c->ink);
    ex_oval(r,u,v,w,h,EX_RGB(0xfff6ee));
    if (abs(2*(r->y-v)+1) < h*2) {
        ex_row_t e = *r;
        const int dy = 2*(r->y-v)+1;
        int a = surface_isqrt(4*h*h - dy*dy) * w / (2*h);
        if (u-a > e.lo) e.lo = u-a;
        if (u+a-1 < e.hi) e.hi = u+a-1;
        int px = u + p->gaze - side*3;
        int py = v + (m == EX_THINKING ? -5 : m == EX_WORKING ? 4 : 0);
        int size = wide ? 13 : ruby ? 20 : 18;
        ex_oval(&e,px,py,size,size+4,c->ink);
        ex_oval(&e,px,py,size-3,size+1,r->y < py-5 ? c->ink : c->iris);
        ex_oval(&e,px,py+8,size-5,size/2,c->flare);
        ex_oval(&e,px,py-3,size-8,size-2,c->ink);
        if (m == EX_PARTY || m == EX_SUCCESS) {
            ex_star(&e,px,py,14+p->beat/35,EX_RGB(0xffffaa));
        } else {
            ex_oval(&e,px-6,py-7,6,6,0xffff);
            ex_oval(&e,px+7,py+5,3,3,0xffff);
        }
    }
    ex_v_bow(r,u-side*(w-2),v-4,u+side*(w+4),v-9,-h+5,5,c->ink);
    ex_v_bow(r,u+side*10,v-h,u+side*42,v-h-6,6,6,c->ink);
    ex_v_bow(r,u+side*19,v-h+5,u+side*38,v-9,3,4,c->ink);
    if (ruby) ex_v_bow(r,u+side*16,v-h+2,u+side*26,v-h-12,2,4,c->ink);
}

static void ex_crew_lips(const ex_row_t *r, const ex_pose_t *p, int x, const ex_paint_t *c)
{
    const ex_mood_t m = p->mood;
    const int y = 62, beat = p->beat;
    if (r->y < 23 || r->y > 103) return;
    ex_v_bow(r,x-7,31,x+6,33,3,3,c->shadow);
    ex_oval(r,x+1,28,3,2,EX_RGB(0xffecd5));
    if (p->speaking && p->amp > 8) {
        const int h = 3 + (p->amp >> 4);
        ex_oval(r,x,y,25,h+3,c->lip);
        ex_oval(r,x,y,22,h,c->ink);
        if (h > 6) ex_oval(r,x,y+h/2,12,h/3,EX_RGB(0xff5570));
    } else if (m == EX_OOPS || m == EX_SLEEPY) {
        int a = m == EX_OOPS ? 13 : 6;
        ex_oval(r,x,y,a,a+beat/35,c->lip);
        ex_oval(r,x,y-2,a-3,a-2+beat/35,c->ink);
        ex_oval(r,x,y+a+3,4,2,EX_RGB(0xffada1));
    } else if (m == EX_LAUGHING || m == EX_HAPPY || m == EX_PARTY || m == EX_SUCCESS) {
        const int h = (m == EX_LAUGHING ? 21 : 15) + beat/40;
        if (r->y < y-10) return;
        const int w = m == EX_SUCCESS ? 29 : 36;
        ex_oval(r,x,y,w,h+3,c->lip);
        ex_oval(r,x,y,w-3,h,c->ink);
        if (r->y >= y+h/3) ex_oval(r,x,y+h*2/3,w/2,h/3,EX_RGB(0xff5570));
        if (r->y < y) ex_oval(r,x,y-10,w-5,9,0xffff);
    } else if (m == EX_LOVE || m == EX_THINKING) {
        x += m == EX_THINKING ? 10 : 0;
        ex_oval(r,x-6,y-5,10,8,c->lip);
        ex_oval(r,x+6,y-5,10,8,c->lip);
        ex_oval(r,x,y+3,12,9,c->lip);
        ex_oval(r,x,y,6,3,c->ink);
        ex_oval(r,x-3,y+7,4,2,EX_RGB(0xff98ab));
    } else {
        int slant = m == EX_PROUD || m == EX_WINK ? 9 : m == EX_CURIOUS ? -6 : 0;
        const int bend = m == EX_ALERT ? -7 :
                         m == EX_WORKING || m == EX_SCANNING ? 0 : 9;
        int w = m == EX_WINK || m == EX_HELLO ? 28 : 22;
        ex_oval(r,x,y+bend+2,14,5,c->lip);
        ex_v_bow(r,x-w,y+slant,x+w,y-slant,bend,7,c->lip);
        ex_v_bow(r,x-w,y+slant-1,x+w,y-slant-1,bend-1,3,c->ink);
        ex_oval(r,x-3,y+bend+4,5,1,EX_RGB(0xff97ad));
    }
}

static void ex_crew_accents(const ex_row_t *r, const ex_pose_t *p, int x, const ex_paint_t *c)
{
    const ex_mood_t m = p->mood;
    const int g = p->beat/35;
    if (m == EX_WORKING || m == EX_THINKING) {
        for (int i = 0; i < 3; ++i) {
            int k = 5 + (glass_sin_q15(p->ms*61u - i*12300u) >> 13);
            ex_oval(r,x+142+i*14,-57-i*16,k+2,k+2,c->rim);
        }
    } else if (m == EX_SLEEPY) {
        for (int i = 0; i < 2; ++i) {
            int u = x + 138 + i * 23, v = -39-i*29-g, w = 7 + 3*i;
            ex_v_line(r,u-w,v,2*w,0,4,c->rim);
            ex_v_line(r,u+w,v,-2*w,2*w,2,c->rim);
            ex_v_line(r,u-w,v+2*w,2*w,0,4,c->rim);
        }
    } else if (m == EX_ALERT || m == EX_CURIOUS) {
        int u = x+154, v = -58-g;
        if (m == EX_CURIOUS) {
            ex_oval(r,u,v,15,14,c->rim);
            ex_oval(r,u,v,8,7,c->sky);
            ex_oval(r,u-11,v+8,7,7,c->sky);
            ex_v_line(r,u+7,v+8,-7,12,3,c->rim);
        } else {
            ex_oval(r,u,v,6,21,EX_RGB(0xff4e4f));
        }
        ex_oval(r,u,v+30,5,5,c->rim);
    } else if (m == EX_SCANNING) {
        int v = (glass_sin_q15(p->ms*48u)*43) >> 15;
        if (abs(r->y-v) <= 1) ex_span(r,x,135*16,p->pearl);
        ex_star(r,x+p->gaze*12,v,14,0xffff);
    } else if (m == EX_LISTENING && !p->companion) {
        for (int s = -1; s <= 1; s += 2)
            for (int i = 0; i < 3; ++i) {
                int h = 16+(glass_sin_q15(p->ms*128u+i*25170u) >> 12);
                if (abs(r->y) < h) ex_span(r,x+s*(152+i*11),3*16,c->rim);
            }
    } else if (m == EX_OOPS) {
        int v = -28 + g*3;
        ex_oval(r,x+145,v,9,14,EX_RGB(0x4fe5ff));
        ex_oval(r,x+142,v-3,3,4,0xffff);
    } else if (m == EX_LOVE) {
        ex_v_heart(r,x+147,-44-g,8+g/2,1,EX_RGB(0xff2967));
        ex_v_heart(r,x-145,32+g,8,-1,EX_RGB(0xff6c99));
    } else {
        ex_star(r,x+151,-32,8+g,c->rim);
        ex_star(r,x-145,-63,18-g,0xffff);
        if (m == EX_WINK || m == EX_PROUD || m == EX_SUCCESS)
            ex_star(r,x+89,17,11+2*g,0xffff);
        if (m == EX_PARTY || m == EX_SUCCESS) {
            for (int i = 0; i < 10; ++i) {
                int v = (p->ms/6u + i*71u)%210u;
                int u = x+(i&1 ? -1 : 1)*(118 + (i*17)%55);
                ex_star(r,u,v-103,6+i%6,i%3 == 0 ? c->rim : i%3 == 1 ? p->light : 0xffff);
            }
        }
    }
}

static void ex_crew(const ex_row_t *panel, const ex_pose_t *p)
{
    const ex_paint_t *c = &ex_paints[p->style - EX_NOVA];
    const bool nova = p->style == EX_NOVA, ruby = p->style == EX_RUBY;
    const int origin = p->companion ? 194 : p->caption ? 201 : 245;
    const int sway = glass_sin_q15(p->ms * (ruby ? 49u : 30u)) >> 13;
    const int dy = (p->cy - (p->caption ? 195 : 222)) / (p->caption ? 4 : 2) + (ruby ? sway : 0);
    const int x = p->cx + (ruby ? sway : 0);
    ex_row_t local = *panel;
    local.y -= origin;
    const ex_row_t *r = &local;
    const int rad = p->caption ? 153 : 186;
    const int center = p->caption ? -24 : -16;
    if (abs(r->y-center) < rad+4) {
        const uint16_t sky = surface_lerp565(c->sky,c->horizon,(r->y-center+rad+4)*252/(2*rad+8));
        ex_oval(r,HUD_W/2,center,rad+4,rad+4,c->rim);
        ex_oval(r,HUD_W/2,center,rad+2,rad+2,c->ink);
        ex_oval(r,HUD_W/2,center,rad-3,rad-3,sky);
    }
    local.y -= dy;
    ex_crew_coif(r,x,p->style,c,sway,p->caption);
    if (r->y > 65 && abs(r->y+dy-center) < rad) {
        /* Keep the shoulders within the medallion, clear of a two-line caption. */
        int d = r->y+dy-center;
        int w = surface_isqrt(rad*rad-d*d);
        ex_row_t coat = *r;
        if (coat.lo < HUD_W/2-w) coat.lo = HUD_W/2-w;
        if (coat.hi > HUD_W/2+w-1) coat.hi = HUD_W/2+w-1;
        ex_oval(&coat,x,191,137,72,c->ink);
        ex_oval(&coat,x,181,121,58,ruby ? c->lip : c->hair);
        ex_oval(&coat,x,187,101,61,c->ink);
        ex_oval(&coat,x,116,42,39,c->shadow);
        ex_oval(&coat,x+2,128,35,27,c->skin);
        if (r->y > 117) {
            ex_span(&coat,x,42*16,c->ink);
            if (r->y == 124 || r->y == 125) ex_span(&coat,x,42*16,c->rim);
            ex_oval(&coat,x,132,11,11,c->rim);
            ex_oval(&coat,x,132,7,7,ruby ? 0xffff : c->hair);
        }
    }
    /* Chin tapers below the cheekbones. */
    static const ex_slice_t face[] = {
        {-119,-30,30},{-94,-79,79},{-59,-98,98},{0,-103,103},
        {32,-96,96},{53,-88,88},{70,-74,74},{90,-49,49},
        {104,-26,26},{110,-12,12},{111,0,0}};
    for (int s = -1; s <= 1; s += 2) {
        ex_oval(r,x+s*101,16,18,27,c->ink);
        ex_oval(r,x+s*101,16,15,24,c->shadow);
    }
    EX_CUT(face,1,c->shadow);
    local.y += 4;
    EX_CUT(face,1,c->skin);
    local.y -= 4;
    ex_crew_fringe(r,x,p->style,c);
    if (nova && r->y >= -32 && r->y <= 29) {
        /* Curved visor, rose tint painted before the lenses and lashes. */
        int d = abs(r->y + 1);
        int w = 119 - d*d/63;
        ex_span(r,x,w*16,d > 28 ? EX_RGB(0xff22ab) : d == 28 ? 0xffff :
                surface_lerp565(EX_RGB(0xfa6fb2),EX_RGB(0xffb6ae),(r->y+32)*4));
        for (int s = -1; s <= 1; s += 2) {
            ex_span(r,x+s*(83-r->y/3),5*16,EX_RGB(0xffccd8));
            ex_span(r,x+s*(93-r->y/3),2*16,EX_RGB(0xffd6e1));
            ex_span(r,x+s*w,4*16,EX_RGB(0xff28a9));
        }
    }
    for (int s = -1; s <= 1; s += 2) {
        int u = x+s*65;
        int v = s*p->tilt/(ruby ? 2 : 3);
        ex_halo(r,u,35+v,31,17,c->blush,p->mood == EX_LOVE ? 185 : 100);
        if (p->mood == EX_WINK || p->mood == EX_HAPPY || p->mood == EX_LOVE)
            for (int i = -1; i <= 1; ++i)
                ex_v_line(r,u+8*i-3,40+v,6,-9,1,c->lip);
        ex_crew_eye(r,p,c,x+s*(ruby ? 44 : 47),s,v);
        int ear = x+s*108;
        if (nova) {
            ex_oval(r,ear+s*8,1,17,31,c->ink);
            ex_oval(r,ear+s*9,1,11,24,c->hair);
            ex_oval(r,ear+s*10,1,5,19,c->rim);
        } else {
            ex_oval(r,ear,38,7,7,EX_RGB(0xffbc2d));
            ex_v_line(r,ear,38,sway,18,1,c->rim);
            ear += sway;
            if (ruby) {
                ex_oval(r,ear,59,13,14,c->ink);
                ex_oval(r,ear,59,11,12,EX_RGB(0xffcd95));
                ex_oval(r,ear-2,56,9,9,EX_RGB(0xfff7d5));
                ex_oval(r,ear-5,54,4,4,0xffff);
            } else {
                ex_star(r,ear,62,21,EX_RGB(0xffaf25));
                ex_star(r,ear,62,13,EX_RGB(0xfff28e));
            }
        }
    }
    if (ruby) ex_oval(r,x+44,45,3,3,c->ink);
    ex_crew_lips(r,p,x+p->gaze/3,c);
    ex_crew_accents(r,p,x,c);
}

#undef EX_CUT
#undef EX_RGB
