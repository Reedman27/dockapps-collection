#!/usr/bin/python3
"""Tiny X11 query/click helper for the wmsystemtray tests.

It talks to libX11 and libXtst directly through ctypes, so the tests need
no xdotool, xwininfo or python-xlib. Commands:

  xtool.py owner ATOM            print the selection owner of ATOM (0 if none)
  xtool.py find INSTANCE         print windows whose WM_CLASS instance matches
  xtool.py children WINDOW       print "id mapped x y w h" for each child
  xtool.py abspos WINDOW         print the window's root x y w h
  xtool.py click X Y [BUTTON]    move the pointer to X,Y and click (XTest)
  xtool.py move X Y              move the pointer only
  xtool.py key KEYSYM            press and release a key (e.g. Escape)
  xtool.py grabbed               print 1 if some client grabs the pointer
  xtool.py popups                print "id x y w h" of mapped override-redirect
                                 top-level windows (menus)
"""
import ctypes
import ctypes.util
import sys
import time

x11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
xtst = ctypes.CDLL(ctypes.util.find_library("Xtst") or "libXtst.so.6")

Window = ctypes.c_ulong
Atom = ctypes.c_ulong


class XWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("depth", ctypes.c_int),
        ("visual", ctypes.c_void_p), ("root", Window),
        ("c_class", ctypes.c_int), ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int), ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong), ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int), ("colormap", ctypes.c_ulong),
        ("map_installed", ctypes.c_int), ("map_state", ctypes.c_int),
        ("all_event_masks", ctypes.c_long), ("your_event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int), ("screen", ctypes.c_void_p),
    ]


class XClassHint(ctypes.Structure):
    _fields_ = [("res_name", ctypes.c_char_p), ("res_class", ctypes.c_char_p)]


x11.XOpenDisplay.restype = ctypes.c_void_p
x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
x11.XDefaultRootWindow.restype = Window
x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
x11.XInternAtom.restype = Atom
x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
x11.XGetSelectionOwner.restype = Window
x11.XGetSelectionOwner.argtypes = [ctypes.c_void_p, Atom]
x11.XQueryTree.argtypes = [ctypes.c_void_p, Window, ctypes.POINTER(Window), ctypes.POINTER(Window),
                           ctypes.POINTER(ctypes.POINTER(Window)), ctypes.POINTER(ctypes.c_uint)]
x11.XGetWindowAttributes.argtypes = [ctypes.c_void_p, Window, ctypes.POINTER(XWindowAttributes)]
x11.XGetClassHint.argtypes = [ctypes.c_void_p, Window, ctypes.POINTER(XClassHint)]
x11.XTranslateCoordinates.argtypes = [ctypes.c_void_p, Window, Window, ctypes.c_int, ctypes.c_int,
                                      ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
                                      ctypes.POINTER(Window)]
x11.XFree.argtypes = [ctypes.c_void_p]
x11.XFlush.argtypes = [ctypes.c_void_p]
x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
x11.XStringToKeysym.restype = ctypes.c_ulong
x11.XStringToKeysym.argtypes = [ctypes.c_char_p]
x11.XKeysymToKeycode.restype = ctypes.c_ubyte
x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x11.XGrabPointer.argtypes = [ctypes.c_void_p, Window, ctypes.c_int, ctypes.c_uint, ctypes.c_int,
                             ctypes.c_int, Window, ctypes.c_ulong, ctypes.c_ulong]
x11.XUngrabPointer.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
xtst.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ulong]
xtst.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
xtst.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]

dpy = x11.XOpenDisplay(None)
if not dpy:
    sys.exit("xtool: cannot open display")
root = x11.XDefaultRootWindow(dpy)


def children(w):
    r, p = Window(), Window()
    kids = ctypes.POINTER(Window)()
    n = ctypes.c_uint()
    if not x11.XQueryTree(dpy, w, ctypes.byref(r), ctypes.byref(p), ctypes.byref(kids), ctypes.byref(n)):
        return []
    out = [kids[i] for i in range(n.value)]
    if kids:
        x11.XFree(kids)
    return out


def attrs(w):
    a = XWindowAttributes()
    x11.XGetWindowAttributes(dpy, w, ctypes.byref(a))
    return a


def instance(w):
    h = XClassHint()
    if not x11.XGetClassHint(dpy, w, ctypes.byref(h)):
        return None
    name = h.res_name.decode() if h.res_name else None
    return name


def walk(w):
    for c in children(w):
        yield c
        yield from walk(c)


def main(argv):
    cmd = argv[1]
    if cmd == "owner":
        print(x11.XGetSelectionOwner(dpy, x11.XInternAtom(dpy, argv[2].encode(), 0)))
    elif cmd == "find":
        for w in walk(root):
            if instance(w) == argv[2]:
                print(w)
    elif cmd == "children":
        for c in children(int(argv[2], 0)):
            a = attrs(c)
            print(c, int(a.map_state == 2), a.x, a.y, a.width, a.height)
    elif cmd == "abspos":
        w = int(argv[2], 0)
        x, y, dummy = ctypes.c_int(), ctypes.c_int(), Window()
        x11.XTranslateCoordinates(dpy, w, root, 0, 0, ctypes.byref(x), ctypes.byref(y), ctypes.byref(dummy))
        a = attrs(w)
        print(x.value, y.value, a.width, a.height)
    elif cmd in ("click", "move"):
        x, y = int(argv[2]), int(argv[3])
        xtst.XTestFakeMotionEvent(dpy, -1, x, y, 0)
        x11.XSync(dpy, 0)
        if cmd == "click":
            button = int(argv[4]) if len(argv) > 4 else 1
            time.sleep(0.05)
            xtst.XTestFakeButtonEvent(dpy, button, 1, 0)
            x11.XSync(dpy, 0)
            time.sleep(0.05)
            xtst.XTestFakeButtonEvent(dpy, button, 0, 0)
        x11.XSync(dpy, 0)
    elif cmd == "key":
        code = x11.XKeysymToKeycode(dpy, x11.XStringToKeysym(argv[2].encode()))
        xtst.XTestFakeKeyEvent(dpy, code, 1, 0)
        xtst.XTestFakeKeyEvent(dpy, code, 0, 0)
        x11.XSync(dpy, 0)
    elif cmd == "popups":
        for c in children(root):
            a = attrs(c)
            if a.map_state == 2 and a.override_redirect:
                print(c, a.x, a.y, a.width, a.height)
    elif cmd == "grabbed":
        # AlreadyGrabbed (1) means another client holds a pointer grab.
        r = x11.XGrabPointer(dpy, root, 0, 0, 1, 1, 0, 0, 0)
        if r == 0:
            x11.XUngrabPointer(dpy, 0)
        x11.XSync(dpy, 0)
        print(1 if r == 1 else 0)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv)
