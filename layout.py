#!/usr/bin/env python3
"""FruitTube: anonymous YouTube browsing for FruitBasket, playing on the phone's own screen.
TEXT(0) status, TEXT(1) selected title, TEXT(2) selected channel, TEXT(3) the volume, TEXT(4) a line about the video, TEXT(5) Playing /
Paused / Loading, TEXT(6) where playback is, TEXT(7) On / Off (skipping marked sections), TEXT(8) the server in use, TEXT(9) how
a server check is going (on the Server page TEXT(4) is its own line). List value: the video's length. Browse and Server show the
same list (an app has one): app.c fills it for the page on screen.
The Video page (1) is the live page (Makefile: PHONE_LIVE_PAGE=1): its picture is slot 0, which app.c repaints."""
import os, sys
# FruitBasket's layout tools: from the clone the Makefile names (FRUITBASKET), by default next to this folder
sys.path.insert(0, os.path.join(os.environ.get('FRUITBASKET') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'FruitBasket'), 'sdk', 'layout'))
from phonekit import App, look
from phonekit.look import pt
from phonekit.ui import *

# The home icon (our own drawing, make_icon.py): the phone's tile and what the game puts on the app's toasts. glyph: until it loads.
ICON = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'icon.png')
app = App(name='FruitTube', slug='fruittube', glyph='audio_play', icon=ICON, version='1.1', author='rigid94',
          description='Anonymous YouTube on the phone screen, with SponsorBlock skipping', **look.app_args())

def still():
    """What the Video page shows until the first picture arrives: black with a gray play mark. The 256 x 256 texture is
    stretched over a 16:9 box, so the mark is drawn narrower by that much."""
    from PIL import Image, ImageDraw
    im = Image.new('RGBA', (256, 256), (0, 0, 0, 255)); d = ImageDraw.Draw(im)
    r, k = 44, 9 / 16
    d.polygon([(128 - r * k * 0.8, 128 - r), (128 - r * k * 0.8, 128 + r), (128 + r * k, 128)], fill=(70, 70, 76, 255))
    return im
VIDEO_TEX = app.picture(still(), 256, slot='VIDEO')   # the first picture: slot 0, the live page's
VIDEO_H = look.W * 9 // 16

# Not tabs: Video is opened by choosing a search result, Server from Browse.
look.use(app, {0: 'Browse', 1: 'Video', 2: 'Server'})

@app.screen
def browse():
    intro = label('TXT_Status', 'Search YouTube without signing in.', 'WIDGET_SUBHEADER_TEXT', LP(m=(pt(15), pt(16), pt(15), pt(8))), color=look.GRAY, size=pt(15), binding=bind_text(TEXT(0)), wrap=True)
    actions = look.group('Actions', [
        look.cell('ROW_Search', 'Search YouTube', text_color=look.LINK, ev='FT_SEARCH'),
        look.cell('ROW_Trending', 'Trending', text_color=look.LINK, ev='FT_TRENDING'),
        look.cell('ROW_Server', 'Server', value_binding=bind_text(TEXT(8)), ev='FT_SERVER', sep=False)])
    results = list_view('LIST_Results', rows=20, icons=['audio_play'], value='time', empty='Search for a video to begin')
    return stack('STACK_Browse', [intro, look.section('TXT_Actions', 'Actions'), actions, look.section('TXT_Results', 'Results'), results], LP(), padding=0)

@app.page(1)
def video():
    screen_ = image('IMG_Video', VIDEO_TEX, LP(look.W, VIDEO_H, ha='HALIGN_CENTER'), color='COLOR_PURE_WHITE', fill=True)
    title = label('TXT_Title', ' ', 'WIDGET_HEADER_TEXT', LP(m=(pt(15), pt(10), pt(15), pt(2))), color=look.INK, size=pt(18), binding=bind_text(TEXT(1)), ellipsis=True, fit=True)
    channel = label('TXT_Channel', ' ', 'WIDGET_SUBHEADER_TEXT', LP(m=(pt(15), 0, pt(15), pt(8))), color=look.GRAY, size=pt(14), binding=bind_text(TEXT(2)), ellipsis=True, fit=True)
    controls = look.group('Controls', [
        look.cell('ROW_PlayPause', 'Play / Pause', value_binding=bind_text(TEXT(5)), text_color=look.LINK, ev='FT_PLAYPAUSE'),
        look.cell('ROW_Seek', 'Back / Forward 10 s', value_binding=bind_text(TEXT(6)), text_color=look.LINK, ev='FT_SEEK', adjust=True),
        look.cell('ROW_Volume', 'Volume', value_binding=bind_text(TEXT(3)), text_color=look.LINK, ev='FT_VOLUME', adjust=True),
        look.cell('ROW_AutoSkip', 'Skip sponsor sections', value_binding=bind_text(TEXT(7)), text_color=look.LINK, ev='FT_AUTOSKIP', sep=False)])
    details = label('TXT_Details', ' ', 'WIDGET_SUBHEADER_TEXT', LP(m=(pt(15), pt(8), pt(15), 0)), color=look.GRAY, size=pt(13), binding=bind_text(TEXT(4)), wrap=True)
    return stack('STACK_Video', [screen_, title, channel, controls, details], LP(), padding=0)

@app.page(2)
def server():
    line = label('TXT_Line', ' ', 'WIDGET_SUBHEADER_TEXT', LP(m=(pt(15), pt(16), pt(15), pt(8))), color=look.GRAY, size=pt(15), binding=bind_text(TEXT(4)), wrap=True)
    actions = look.group('ServerActions', [
        look.cell('ROW_Add', 'Add your own server', text_color=look.LINK, ev='FT_ADD'),
        look.cell('ROW_Check', 'Check servers', value_binding=bind_text(TEXT(9)), text_color=look.LINK, ev='FT_CHECK', sep=False)])
    servers = list_view('LIST_Results', rows=20, icons=['audio_play'], chevron=False, empty=' ')
    note = label('TXT_Note', 'The servers are public Invidious sites run by volunteers. The one that is asked sees your searches and videos, but no Google account or API key is used.', 'WIDGET_SUBHEADER_TEXT', LP(m=(pt(15), pt(12), pt(15), pt(12))), color=look.GRAY, size=pt(13), wrap=True)
    return stack('STACK_Server', [line, actions, note, look.section('TXT_Servers', 'Servers'), servers], LP(), padding=0)

if __name__ == '__main__': app.main()
