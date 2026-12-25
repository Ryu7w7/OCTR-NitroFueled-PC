"""Online main menu layout (ui/octane_lobby_main.igz), applied after ranked_main_button (online_mode.py):
the secondary buttons in a row along the top (Hall of Fame, Pit Stop, Wumpa Challenges, Friends, left/right
between them) and the three main ones in a straight, larger column on the right (Matchmaking, Ranked, Private
Match). Data only: placeable position (+0x60/+0x64) and scale (+0x84/+0x88), and the native navigation of each
button's CGuiBehaviorOctaneNavigationItem (_leftItem +0x100, _rightItem +0x108, _upItem +0x110, _downItem +0x118).
Positions are offsets from the button list's centre (about screen 1456,544 at 1920x1080).
"""
import struct

from igz_file import Igz

MATCHMAKING, PRIVATE = 0x970, 0xa90
FRIENDS, PIT_STOP, WUMPA = 0xf50, 0x1070, 0x6c0
LEFT, RIGHT, UP, DOWN = 0x100, 0x108, 0x110, 0x118
MAIN_X, MAIN_Y, MAIN_SCALE = 40.0, (-200.0, 0.0, 200.0), 1.15
TAB_Y, TAB_X, TAB_SCALE = -469.0, (-766.0, -421.0, -76.0, 269.0), 0.55   # a la derecha de Miembros de la sala
PANEL = 0x5a0                  # panel azul de la derecha (916x1080): se quita (escala 0, fuera de pantalla)


def _named(g, name):
    for off, kind in g.objects():
        if kind == 'igGuiPlaceable':
            try:
                if g.strings[g.u64(off + 0x28)] == name:
                    return off
            except IndexError:
                pass
    raise ValueError('no ' + name + ' in the main lobby')


def lobby_layout(blob):
    g = Igz(blob)
    ranked, hall = _named(g, 'OCTR_RANKED_BUTTON'), _named(g, 'OCTR_HALL_OF_FAME_BUTTON')
    objects = dict(g.objects())

    def nav(button):
        behaviors = g.u64(button + 0xe8)
        item = g.u64(behaviors + 0x28) if behaviors else 0
        if objects.get(item) != 'CGuiBehaviorOctaneNavigationItem':
            raise ValueError(f'unsupported main lobby button {button:#x}')
        return item

    def link(button, field, target):
        at = nav(button) + field
        g.set_u64(at, target)
        if target:
            g.add_site('ROFS', at)
        elif at in g.sites['ROFS']:
            g.sites['ROFS'].remove(at)

    def place(button, x, y, scale):
        struct.pack_into('<ff', g.data, button + 0x60, x, y)
        struct.pack_into('<ff', g.data, button + 0x84, scale, scale)

    main = (MATCHMAKING, ranked, PRIVATE)
    tabs = (hall, PIT_STOP, WUMPA, FRIENDS)
    for button in main + tabs:
        nav(button)
    for button, y in zip(main, MAIN_Y):
        place(button, MAIN_X, y, MAIN_SCALE)
        link(button, LEFT, 0)
        link(button, RIGHT, 0)
    for i, button in enumerate(main):
        link(button, UP, main[i - 1] if i else hall)
        link(button, DOWN, main[i + 1] if i + 1 < len(main) else 0)
    for i, (button, x) in enumerate(zip(tabs, TAB_X)):
        place(button, x, TAB_Y, TAB_SCALE)
        link(button, LEFT, tabs[i - 1] if i else 0)
        link(button, RIGHT, tabs[i + 1] if i + 1 < len(tabs) else 0)
        link(button, UP, 0)
        link(button, DOWN, MATCHMAKING)
    struct.pack_into('<ff', g.data, PANEL + 0x60, 5000.0, 5000.0)
    struct.pack_into('<ff', g.data, PANEL + 0x84, 0.0, 0.0)
    # the menu's root (1920x1080, with the menus' behaviours) named OCTR_MAIN_LOBBY, as online_mode.lobby_card names
    # the private room's: the runtime's lobby update knows by it that the main online menu is on screen (the overlay's
    # player card shows there)
    roots = [off for off, kind in objects.items() if kind == 'igGuiPlaceable'
             and struct.unpack_from('<2f', g.data, off + 0x90) == (1920.0, 1080.0) and g.u64(off + 0xe8)
             and not g.u64(off + 0x28)]
    if roots:
        g.set_u64(roots[0] + 0x28, g.string_index('OCTR_MAIN_LOBBY'))
        g.add_site('RSTT', roots[0] + 0x28)
    return g.build()
