# The window of the .dmg, for dmgbuild; scripts/package.sh runs it. The places of the icons are also in
# scripts/dmg_picture.m, which draws what is behind them.
files = [(defines["app"], "Livebeat.app")]  # noqa: F821
symlinks = {"Applications": "/Applications"}
background = defines["picture"]  # noqa: F821

window_rect = ((240, 200), (640, 400))
icon_locations = {"Livebeat.app": (170, 190), "Applications": (470, 190)}
icon_size = 128
text_size = 13

format = "ULMO"
