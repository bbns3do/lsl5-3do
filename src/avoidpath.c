/* AvoidPath: SCI1 polygon pathfinding.
   A C89 port of the algorithm in ScummVM's engines/sci/engine/kpathing.cpp
   (visibility graph over the obstacle polygons + A*), with fixed-size pools
   instead of dynamic lists.

   Polygon types: 0 total access, 1 nearest access, 2 barred access,
   3 contained access.  Rooms give a list of Polygon objects (points, size,
   type); the path comes back as a heap array of x,y words ended by
   0x7777,0x7777, which the script frees with Memory. */
#include <string.h>
#include "vm.h"

#define LAST_POINT   0x7777
#define MAX_VERTS    640
#define MAX_POLYS    64
#define HUGE_DIST    0xFFFFFFFFUL

enum { P_TOTAL = 0, P_NEAREST = 1, P_BARRED = 2, P_CONTAINED = 3 };
enum { C_OUTSIDE = 0, C_EDGE = 1, C_INSIDE = 2 };
enum { PF_OK = 0, PF_ERROR = -1, PF_FATAL = -2 };

typedef struct { int x, y; } Pt;
typedef struct { int x, y; } FPt;    /* fixed point, 8 fraction bits */
#define FX(i) ((i) << 8)

typedef struct Vtx {
    Pt v;
    struct Vtx *next, *prev;
    u32 costF, costG;
    struct Vtx *pathPrev;
    u8 open, closed;
} Vtx;

typedef struct { int type; Vtx *head; int alive; } Poly;

static Vtx  s_vtx[MAX_VERTS];
static int  s_nvtx;
static Poly s_poly[MAX_POLYS];
static int  s_order[MAX_POLYS];      /* polygon list order (indices into s_poly) */
static int  s_npoly;
static Vtx *s_index[MAX_VERTS];
static int  s_count;
static Vtx *s_start, *s_end;
static Pt   s_prepend, s_append;
static int  s_havePrepend, s_haveAppend;
static int  s_width = 320, s_height = 190;

static int pt_eq(Pt a, Pt b) { return a.x == b.x && a.y == b.y; }
static u32 sqr_dist(Pt a, Pt b) { int dx = a.x - b.x, dy = a.y - b.y; return (u32)(dx * dx + dy * dy); }
static u32 isqrt(u32 n)
{
    u32 r = 0, b = 1UL << 30;
    while (b > n) b >>= 2;
    while (b) {
        if (n >= r + b) { n -= r + b; r = (r >> 1) + b; } else r >>= 1;
        b >>= 2;
    }
    return r;
}
/* q / d in 8.8 fixed point without overflowing 32 bits (|q| up to ~2^27) */
static int divfx(int q, int d)
{
    int neg = 0, w, r;
    if (d < 0) { d = -d; q = -q; }
    if (q < 0) { q = -q; neg = 1; }
    w = q / d; r = q % d;
    w = (w << 8) + (int)(((u32)r << 8) / (u32)d);
    return neg ? -w : w;
}
static int fx_floor(int f) { return f >> 8; }            /* arithmetic shift = floor */
static Pt fpt_round(FPt f) { Pt p; p.x = (f.x + 128) >> 8; p.y = (f.y + 128) >> 8; return p; }

#define VHAS_EDGES(v) ((v) != (v)->next)

static Vtx *new_vtx(Pt p)
{
    Vtx *v;
    if (s_nvtx >= MAX_VERTS) return NULL;
    v = &s_vtx[s_nvtx++];
    memset(v, 0, sizeof(*v));
    v->v = p;
    v->costG = HUGE_DIST;
    return v;
}

static void insert_at_end(Poly *pl, Vtx *e)
{
    if (!pl->head) { e->next = e->prev = e; pl->head = e; }
    else {
        e->next = pl->head; e->prev = pl->head->prev;
        pl->head->prev = e; e->prev->next = e;
    }
}
static void insert_head(Poly *pl, Vtx *e) { insert_at_end(pl, e); pl->head = e; }
static void insert_after(Vtx *l, Vtx *e) { e->prev = l; e->next = l->next; l->next->prev = e; l->next = e; }
static void reverse(Poly *pl)
{
    Vtx *e = pl->head, *t;
    if (!e) return;
    do { t = e->prev; e->prev = e->next; e->next = t; e = e->next; } while (e != pl->head);
}

#define FOREACH(v, pl) for ((v) = (pl)->head; (v); (v) = ((v)->next == (pl)->head ? NULL : (v)->next))

static int area(Pt a, Pt b, Pt c) { return (b.x - a.x) * (a.y - c.y) - (c.x - a.x) * (a.y - b.y); }
static int left(Pt a, Pt b, Pt c) { return area(a, b, c) > 0; }
static int collinear(Pt a, Pt b, Pt c) { return area(a, b, c) == 0; }
static int between(Pt a, Pt b, Pt c)
{
    if (!collinear(a, b, c)) return 0;
    if (a.x != b.x) return (a.x <= c.x && c.x <= b.x) || (a.x >= c.x && c.x >= b.x);
    return (a.y <= c.y && c.y <= b.y) || (a.y >= c.y && c.y >= b.y);
}
static int intersect_proper(Pt a, Pt b, Pt c, Pt d)
{
    int ab = (left(a, b, c) && left(b, a, d)) || (left(a, b, d) && left(b, a, c));
    int cd = (left(c, d, a) && left(d, c, b)) || (left(c, d, b) && left(d, c, a));
    return ab && cd;
}

static int contained(Pt p, Poly *pl)
{
    int lcross = 0, rcross = 0;
    Vtx *vx;
    FOREACH(vx, pl) {
        Pt v1 = vx->v, v2 = vx->next->v;
        int rstrad, lstrad;
        if (pt_eq(p, v1)) return C_EDGE;
        rstrad = (v1.y < p.y) != (v2.y < p.y);
        lstrad = (v1.y > p.y) != (v2.y > p.y);
        if (lstrad || rstrad) {
            int x = v2.x * v1.y - v1.x * v2.y + (v1.x - v2.x) * p.y;
            int xq = v1.y - v2.y;
            if (xq < 0) { x = -x; xq = -xq; }
            if (rstrad && x > xq * p.x) rcross++;
            else if (lstrad && x < xq * p.x) lcross++;
        }
    }
    if ((lcross + rcross) % 2 == 1) return C_EDGE;
    if (rcross % 2 == 1) return pl->type == P_CONTAINED ? C_OUTSIDE : C_INSIDE;
    return pl->type == P_CONTAINED ? C_INSIDE : C_OUTSIDE;
}

static int poly_area(Poly *pl)
{
    Vtx *first = pl->head, *v = first->next;
    int size = 0;
    while (v->next != first) { size += area(first->v, v->v, v->next->v); v = v->next; }
    return size;
}

static void fix_vertex_order(Poly *pl)
{
    int a = poly_area(pl);
    if ((a > 0 && pl->type == P_CONTAINED) || (a < 0 && pl->type != P_CONTAINED)) reverse(pl);
}

static int inside(Pt p, Vtx *vx)
{
    if (VHAS_EDGES(vx)) {
        Pt prev = vx->prev->v, next = vx->next->v, cur = vx->v;
        if (left(prev, cur, next)) { if (left(cur, next, p) && left(prev, cur, p)) return 1; }
        else { if (left(cur, next, p) || left(prev, cur, p)) return 1; }
    }
    return 0;
}

static int visible(Vtx *cur, Vtx *vx)
{
    int j, sx0, sx1, sy0, sy1;
    if (vx == cur || inside(vx->v, cur) || inside(cur->v, vx)) return 0;
    sx0 = cur->v.x < vx->v.x ? cur->v.x : vx->v.x; sx1 = cur->v.x ^ vx->v.x ^ sx0;
    sy0 = cur->v.y < vx->v.y ? cur->v.y : vx->v.y; sy1 = cur->v.y ^ vx->v.y ^ sy0;
    for (j = 0; j < s_count; j++) {
        Vtx *e = s_index[j];
        Pt p0, p1;
        if (!VHAS_EDGES(e)) continue;
        /* exact bounding-box reject: an edge whose box misses the segment's
           box can neither hold a point of it (between) nor cross it */
        p0 = e->v; p1 = e->next->v;
        if ((p0.x < sx0 && p1.x < sx0) || (p0.x > sx1 && p1.x > sx1) ||
            (p0.y < sy0 && p1.y < sy0) || (p0.y > sy1 && p1.y > sy1)) continue;
        if (between(cur->v, vx->v, e->v)) {
            if (inside(cur->v, e) || inside(vx->v, e)) return 0;
            continue;
        }
        if (intersect_proper(cur->v, vx->v, e->v, e->next->v)) return 0;
    }
    return 1;
}

static int edge_on_border(Pt p, Pt q)
{
    return (p.x == 0 && q.x == 0) || (p.y == 0 && q.y == 0) ||
           (p.x == s_width - 1 && q.x == s_width - 1) || (p.y == s_height - 1 && q.y == s_height - 1);
}
static int point_on_border(Pt p) { return p.x == 0 || p.x == s_width - 1 || p.y == 0 || p.y == s_height - 1; }

static int find_free_point(FPt f, Poly *pl, Pt *ret)
{
    Pt p;
    p = fpt_round(f);
    if (contained(p, pl) != C_INSIDE) { *ret = p; return PF_OK; }
    p.x = fx_floor(f.x); p.y = fx_floor(f.y);
    if (contained(p, pl) == C_INSIDE) {
        p.x++;
        if (contained(p, pl) == C_INSIDE) {
            p.y++;
            if (contained(p, pl) == C_INSIDE) {
                p.x--;
                if (contained(p, pl) == C_INSIDE) return PF_FATAL;
            }
        }
    }
    *ret = p;
    return PF_OK;
}

static int find_near_point(Pt p, Poly *pl, Pt *ret)
{
    Vtx *vx;
    FPt nearp;
    u32 dist = HUGE_DIST;
    nearp.x = FX(p.x); nearp.y = FX(p.y);
    FOREACH(vx, pl) {
        Pt p1 = vx->v, p2 = vx->next->v;
        int len2, dot;
        FPt np;
        u32 nd;
        if (pl->type != P_CONTAINED && edge_on_border(p1, p2)) continue;
        len2 = (int)sqr_dist(p1, p2);
        dot = (p.x - p1.x) * (p2.x - p1.x) + (p.y - p1.y) * (p2.y - p1.y);
        if (len2 <= 0 || dot <= 0) { np.x = FX(p1.x); np.y = FX(p1.y); }
        else if (dot >= len2) { np.x = FX(p2.x); np.y = FX(p2.y); }
        else {
            np.x = FX(p1.x) + divfx(dot * (p2.x - p1.x), len2);
            np.y = FX(p1.y) + divfx(dot * (p2.y - p1.y), len2);
        }
        nd = sqr_dist(p, fpt_round(np));
        if (nd < dist) { nearp = np; dist = nd; }
    }
    return find_free_point(nearp, pl, ret);
}

/* intersection of segment (a,b) with edge (c,d), excluding the edge's
   end points: s along (a,b) in [0,1], t along (c,d) in (0,1) */
static int intersection(Pt a, Pt b, Vtx *vx, FPt *ret)
{
    Pt c = vx->v, d = vx->next->v;
    int denom, ns, nt;
    denom = a.x * (d.y - c.y) + b.x * (c.y - d.y) + d.x * (b.y - a.y) + c.x * (a.y - b.y);
    if (denom == 0) return PF_ERROR;
    ns = a.x * (d.y - c.y) + c.x * (a.y - d.y) + d.x * (c.y - a.y);
    nt = -(a.x * (c.y - b.y) + b.x * (a.y - c.y) + c.x * (b.y - a.y));
    if (denom < 0) { denom = -denom; ns = -ns; nt = -nt; }
    if (0 <= ns && ns <= denom && 0 < nt && nt < denom) {
        ret->x = FX(a.x) + divfx(ns * (b.x - a.x), denom);
        ret->y = FX(a.y) + divfx(ns * (b.y - a.y), denom);
        return PF_OK;
    }
    return PF_ERROR;
}

static int nearest_intersection(Pt p, Pt q, Pt *ret)
{
    int k;
    FPt isec;
    Poly *ipl = NULL;
    u32 dist = HUGE_DIST;
    isec.x = isec.y = 0;
    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        Vtx *vx;
        if (!pl->alive) continue;
        FOREACH(vx, pl) {
            u32 nd;
            FPt ni;
            if (between(p, q, vx->v)) {
                if (inside(q, vx)) { ni.x = FX(vx->v.x); ni.y = FX(vx->v.y); }
                else continue;
            } else {
                if (!left(vx->v, vx->next->v, q)) continue;
                if (intersection(p, q, vx, &ni) != PF_OK) continue;
            }
            nd = sqr_dist(p, fpt_round(ni));
            if (nd < dist) { ipl = pl; isec = ni; dist = nd; }
        }
    }
    if (dist == HUGE_DIST) return PF_ERROR;
    return find_free_point(isec, ipl, ret);
}

static int nearby_polygon(Pt p, Poly *pl)
{
    Pt a = p, b = p, c = p, d = p;
    a.y++; b.y--; c.x++; d.x--;
    return contained(a, pl) != C_INSIDE || contained(b, pl) != C_INSIDE ||
           contained(c, pl) != C_INSIDE || contained(d, pl) != C_INSIDE;
}

static int fixup_start(Pt start, Pt *ns)
{
    int k;
    *ns = start;
    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        int cont, type;
        if (!pl->alive) continue;
        cont = contained(start, pl);
        type = pl->type;
        if (type == P_TOTAL) {
            if (cont != C_OUTSIDE) pl->alive = 0;
            continue;
        }
        if (type == P_CONTAINED && cont == C_INSIDE && !nearby_polygon(start, pl)) { pl->alive = 0; continue; }
        if (type == P_CONTAINED || type == P_BARRED || type == P_NEAREST) {
            if (cont != C_OUTSIDE) {
                if (s_havePrepend) break;
                if (find_near_point(start, pl, ns) != PF_OK) return PF_FATAL;
                if (!pt_eq(start, *ns)) { s_prepend = start; s_havePrepend = 1; }
            }
        }
    }
    return PF_OK;
}

static int fixup_end(Pt end, Pt *ne)
{
    int k;
    *ne = end;
    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        int cont, type;
        if (!pl->alive) continue;
        cont = contained(end, pl);
        type = pl->type;
        if (type == P_TOTAL) {
            if (cont != C_OUTSIDE) pl->alive = 0;
            continue;
        }
        if (cont != C_OUTSIDE) {
            if (s_haveAppend) break;
            if (find_near_point(end, pl, ne) != PF_OK) return PF_FATAL;
            if (type == P_NEAREST && !pt_eq(end, *ne)) { s_append = end; s_haveAppend = 1; }
        }
    }
    return PF_OK;
}

static Vtx *merge_point(Pt v)
{
    int k;
    Vtx *vx, *nv;
    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        if (!pl->alive) continue;
        FOREACH(vx, pl) if (pt_eq(vx->v, v)) return vx;
    }
    nv = new_vtx(v);
    if (!nv) return NULL;
    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        if (!pl->alive || !VHAS_EDGES(pl->head)) continue;
        FOREACH(vx, pl) {
            if (between(vx->v, vx->next->v, v)) { insert_after(vx, nv); return nv; }
        }
    }
    /* single-vertex polygon at the front of the list */
    if (s_npoly >= MAX_POLYS) return nv;
    s_poly[s_npoly].type = P_BARRED; s_poly[s_npoly].head = NULL; s_poly[s_npoly].alive = 1;
    insert_head(&s_poly[s_npoly], nv);
    memmove(s_order + 1, s_order, sizeof(int) * s_npoly);
    s_order[0] = s_npoly;
    s_npoly++;
    return nv;
}

static int sel_points = -2, sel_size = -2, sel_type = -2;
static void need_selectors(void)
{
    if (sel_points == -2) {
        sel_points = vm_find_selector("points");
        sel_size = vm_find_selector("size");
        sel_type = vm_find_selector("type");
    }
}

static int convert_polygon(u16 obj, Poly *pl)
{
    u16 pts;
    int size, i;
    if (!vm_is_object(obj) || sel_points < 0 || sel_size < 0 || sel_type < 0) return 0;
    pts = vm_get_prop(obj, sel_points);
    size = (s16)vm_get_prop(obj, sel_size);
    if (size <= 0 || pts < 0x400) return 0;
    pl->type = (s16)vm_get_prop(obj, sel_type);
    pl->head = NULL;
    pl->alive = 1;
    for (i = 0; i < size; i++) {
        Pt p;
        Vtx *v;
        p.x = (s16)HR(pts + i * 4); p.y = (s16)HR(pts + i * 4 + 2);
        v = new_vtx(p);
        if (!v) return 0;
        insert_head(pl, v);
    }
    fix_vertex_order(pl);
    return 1;
}

static void astar(void)
{
    s_start->costG = 0;
    s_start->costF = isqrt(sqr_dist(s_start->v, s_end->v));
    s_start->open = 1;
    for (;;) {
        Vtx *vmin = NULL;
        u32 mn = HUGE_DIST;
        int i;
        for (i = 0; i < s_count; i++) {
            Vtx *v = s_index[i];
            if (v->open && v->costF < mn) { vmin = v; mn = v->costF; }
        }
        if (!vmin || vmin == s_end) break;
        vmin->open = 0; vmin->closed = 1;
        plat_audio_poll();
        for (i = 0; i < s_count; i++) {
            Vtx *v = s_index[i];
            u32 nd;
            if (v->closed || !visible(vmin, v)) continue;
            v->open = 1;
            nd = vmin->costG + isqrt(sqr_dist(vmin->v, v->v));
            if (point_on_border(v->v)) nd += 10000;
            if (nd < v->costG) {
                v->costG = nd;
                v->costF = nd + isqrt(sqr_dist(v->v, s_end->v));
                v->pathPrev = vmin;
            }
        }
    }
}

#ifndef TDO
#include <stdio.h>
#include <stdlib.h>
#endif
static Pt s_reqStart, s_reqEnd;
static u16 out_path(Pt *pts, int n)
{
    u16 p = heap_alloc((u16)((n + 1) * 4));
    int i;
#ifndef TDO
    if (DBG_ENV("APLOG")) {
        fprintf(stderr, "APROOM %d\n", (s16)HR(vm_globals() + 11 * 2));
        fprintf(stderr, "AP %d,%d -> %d,%d :", s_reqStart.x, s_reqStart.y, s_reqEnd.x, s_reqEnd.y);
        for (i = 0; i < n; i++) fprintf(stderr, " %d,%d", pts[i].x, pts[i].y);
        fprintf(stderr, "\n");
    }
#endif
    if (!p) return 0;
    for (i = 0; i < n; i++) { HW(p + i * 4, (u16)pts[i].x); HW(p + i * 4 + 2, (u16)pts[i].y); }
    HW(p + n * 4, LAST_POINT); HW(p + n * 4 + 2, LAST_POINT);
    return p;
}

u16 k_AvoidPath(int argc, u16 *argv)
{
    Pt start, end, ns, ne, path[MAX_VERTS + 3];
    u16 list;
    int opt = 1, n, k;
    need_selectors();
    start.x = (s16)argv[0]; start.y = (s16)argv[1];
    s_nvtx = 0; s_npoly = 0; s_count = 0;
    s_havePrepend = s_haveAppend = 0;

    if (argc == 3) {          /* is the point inside this polygon? */
        Poly pl;
        if (!convert_polygon(argv[2], &pl)) return 0;
        pl.type = P_BARRED;
        return (u16)(contained(start, &pl) != C_OUTSIDE);
    }
    if (argc < 5) return 0;

    end.x = (s16)argv[2]; end.y = (s16)argv[3];
    s_reqStart = start; s_reqEnd = end;
    list = argv[4];
    if (argc > 6) opt = argv[6];

    if (list >= 0x400) {
        u16 nd;
        for (nd = HR(list); nd && s_npoly < MAX_POLYS; nd = HR(nd + 2)) {
            u16 obj = HR(nd + 6);
            if (obj && convert_polygon(obj, &s_poly[s_npoly])) {
#ifndef TDO
                if (DBG_ENV("APLOG")) {
                    u16 pts = vm_get_prop(obj, sel_points); int sz = (s16)vm_get_prop(obj, sel_size), q;
                    fprintf(stderr, "POLY %d", s_poly[s_npoly].type);
                    for (q = 0; q < sz; q++) fprintf(stderr, " %d,%d", (s16)HR(pts + q * 4), (s16)HR(pts + q * 4 + 2));
                    fprintf(stderr, "\n");
                }
#endif
                s_order[s_npoly] = s_npoly; s_npoly++;
            }
        }
    }
    if (opt == 0) {
        for (k = 0; k < s_npoly; k++) {
            if (s_poly[k].type == P_TOTAL) s_poly[k].alive = 0;
            else if (s_poly[k].type == P_NEAREST) s_poly[k].type = P_TOTAL;
        }
    }
    if (fixup_start(start, &ns) != PF_OK || fixup_end(end, &ne) != PF_OK) {
        path[0] = start; path[1] = end;
        return out_path(path, 2);
    }
    if (opt == 0) {
        if (!s_havePrepend) {
            int err = nearest_intersection(start, ne, &ns);
            if (err == PF_FATAL) { path[0] = start; path[1] = end; return out_path(path, 2); }
            if (err == PF_OK) { s_prepend = start; s_havePrepend = 1; }
        }
    } else if ((s16)HR(vm_globals() + 11 * 2) == 660 && ns.x == 67 && ns.y == 131 && ne.x == 229 && ne.y == 101) {
        /* ScummVM's workaround for LSL5 room 660 (Patti to the control room) */
        s_prepend = ns; s_havePrepend = 1;
        ns.x = 77; ns.y = 107;
    }

    s_start = merge_point(ns);
    s_end = merge_point(ne);
    if (!s_start || !s_end) { path[0] = start; path[1] = end; return out_path(path, 2); }

    for (k = 0; k < s_npoly; k++) {
        Poly *pl = &s_poly[s_order[k]];
        Vtx *vx;
        if (!pl->alive) continue;
        FOREACH(vx, pl) if (s_count < MAX_VERTS) s_index[s_count++] = vx;
    }

    astar();

    n = 0;
    if (!s_end->pathPrev) {
        /* unreachable: just the (fixed up) start */
        path[n++] = s_havePrepend ? s_prepend : s_start->v;
        path[n++] = s_start->v;
        return out_path(path, n);
    }
    if (s_havePrepend) path[n++] = s_prepend;
    {
        Vtx *v;
        int len = 0, i;
        for (v = s_end; v; v = v->pathPrev) len++;
        v = s_end;
        for (i = len - 1; i >= 0; i--) { path[n + i] = v->v; v = v->pathPrev; }
        n += len;
    }
    if (s_haveAppend) path[n++] = s_append;
    return out_path(path, n);
}
