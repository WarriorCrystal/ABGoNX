"""Make the port's icons from the APK's launcher icon (res/drawable-xxxhdpi-v4/app_icon.png).

usage: python make_icons.py <app_icon.png> <out .ico> <out .jpg>
  .ico: the Windows exe's icon (16-256 px).  .jpg: the Switch title icon (256x256, JPEG, no alpha).
"""
import sys
from PIL import Image

src, ico, jpg = sys.argv[1:4]
im = Image.open(src).convert('RGBA')
im.save(ico, sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
big = im.resize((256, 256), Image.LANCZOS)
flat = Image.new('RGB', big.size, (255, 255, 255))     # the Switch menu shows no transparency
flat.paste(big, mask=big.split()[3])
flat.save(jpg, quality=95)
print('icons: %s, %s' % (ico, jpg))
