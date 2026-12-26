"""A painted winter panorama from a game picture (m10.jpg), for the resort map sketch."""
from PIL import Image, ImageFilter
import numpy as np
im = Image.open("img/m10.jpg").convert("RGB")
a = np.asarray(im).astype(float) / 255
lum = a @ [0.3, 0.59, 0.11]
H, W = lum.shape
lab = np.asarray(Image.fromarray((lum * 255).astype("uint8")).filter(ImageFilter.GaussianBlur(60))).astype(float) / 255
ridge = np.array([max((y for y in range(200, 420) if lum[y, x] > 0.62), default=270) for x in range(W)])
ridge = np.convolve(np.pad(ridge, 4, mode="edge"), np.ones(9) / 9, "valid")
y = np.arange(H)[:, None]
sky = y < ridge[None, :]
t = np.clip((lum - lab) * 3.4 + 0.60 + np.clip((620 - y) / 620, 0, 1) * 0.30, 0, 1)
stops = np.array([0, .28, .5, .72, 1.0])
cols = np.array([[52, 92, 112], [92, 138, 158], [160, 194, 214], [218, 232, 240], [252, 252, 250]])
out = np.stack([np.interp(t, stops, cols[:, c]) for c in range(3)], -1)
g = np.clip(y / 300, 0, 1)[..., None]
skyc = np.array([88, 142, 196]) * (1 - g) + np.array([214, 230, 240]) * g
far = np.clip((450 - y) / 190, 0, 1)[..., None] * 0.62   # distance pales towards the sky
out = out * (1 - far) + np.array([206, 224, 238]) * far
out = np.where(sky[..., None], np.broadcast_to(skyc, out.shape), out)
img = Image.fromarray(out.astype("uint8")).filter(ImageFilter.MedianFilter(7)).filter(ImageFilter.ModeFilter(7)).filter(ImageFilter.SMOOTH)
img.save("img/panorama.jpg", quality=90)
