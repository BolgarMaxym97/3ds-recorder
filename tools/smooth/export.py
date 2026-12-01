# Our own ONNX export of Practical-RIFE 4.17.lite (MIT, hzwer) for web/smooth.js (Smooth 60).
# The network below is a reviewed copy of the release's train_log/IFNet_HDv3.py (inference path only) and
# the repo's model/warplayer.py; the weights (train_log/flownet.pkl of the 4.17.lite download in
# Practical-RIFE's README) are loaded as tensors only (weights_only: no code from the pickle runs).
# Usage: python3 tools/smooth/export.py train_log/flownet.pkl <out dir>   (torch, onnx)
import sys, torch, torch.nn as nn, torch.nn.functional as F

def warp(x, flow):
    n, _, h, w = flow.shape
    gx = torch.linspace(-1.0, 1.0, w).view(1, 1, 1, w).expand(n, -1, h, -1)
    gy = torch.linspace(-1.0, 1.0, h).view(1, 1, h, 1).expand(n, -1, -1, w)
    f = torch.cat([flow[:, 0:1] / ((x.shape[3] - 1.0) / 2.0), flow[:, 1:2] / ((x.shape[2] - 1.0) / 2.0)], 1)
    g = (torch.cat([gx, gy], 1) + f).permute(0, 2, 3, 1)
    return F.grid_sample(x, g, mode='bilinear', padding_mode='border', align_corners=True)

def conv(i, o, k=3, s=1, p=1, d=1):
    return nn.Sequential(nn.Conv2d(i, o, k, s, p, dilation=d, bias=True), nn.LeakyReLU(0.2, True))

class Head(nn.Module):
    def __init__(self):
        super().__init__()
        self.cnn0 = nn.Conv2d(3, 16, 3, 2, 1); self.cnn1 = nn.Conv2d(16, 16, 3, 1, 1)
        self.cnn2 = nn.Conv2d(16, 16, 3, 1, 1); self.cnn3 = nn.ConvTranspose2d(16, 4, 4, 2, 1)
        self.relu = nn.LeakyReLU(0.2, True)
    def forward(self, x):
        x = self.relu(self.cnn0(x)); x = self.relu(self.cnn1(x)); x = self.relu(self.cnn2(x))
        return self.cnn3(x)

class ResConv(nn.Module):
    def __init__(self, c):
        super().__init__()
        self.conv = nn.Conv2d(c, c, 3, 1, 1)
        self.beta = nn.Parameter(torch.ones((1, c, 1, 1)))
        self.relu = nn.LeakyReLU(0.2, True)
    def forward(self, x):
        return self.relu(self.conv(x) * self.beta + x)

class IFBlock(nn.Module):
    def __init__(self, i, c):
        super().__init__()
        self.conv0 = nn.Sequential(conv(i, c // 2, 3, 2, 1), conv(c // 2, c, 3, 2, 1))
        self.convblock = nn.Sequential(*[ResConv(c) for _ in range(8)])
        self.lastconv = nn.Sequential(nn.ConvTranspose2d(c, 4 * 6, 4, 2, 1), nn.PixelShuffle(2))
    def forward(self, x, flow, scale):
        x = F.interpolate(x, scale_factor=1. / scale, mode="bilinear", align_corners=False)
        if flow is not None:
            flow = F.interpolate(flow, scale_factor=1. / scale, mode="bilinear", align_corners=False) * 1. / scale
            x = torch.cat((x, flow), 1)
        tmp = self.lastconv(self.convblock(self.conv0(x)))
        tmp = F.interpolate(tmp, scale_factor=scale, mode="bilinear", align_corners=False)
        return tmp[:, :4] * scale, tmp[:, 4:5]

class IFNet(nn.Module):
    def __init__(self):
        super().__init__()
        self.block0 = IFBlock(7 + 8, 128); self.block1 = IFBlock(8 + 4 + 8, 96)
        self.block2 = IFBlock(8 + 4 + 8, 64); self.block3 = IFBlock(8 + 4 + 8, 48)
        self.encode = Head()
    def forward(self, img0, img1, timestep):
        f0, f1 = self.encode(img0), self.encode(img1)
        blocks = [self.block0, self.block1, self.block2, self.block3]
        flow = mask = None
        w0, w1 = img0, img1
        for i, sc in enumerate([8, 4, 2, 1]):
            if flow is None:
                flow, mask = blocks[i](torch.cat((img0, img1, f0, f1, timestep), 1), None, sc)
            else:
                fd, mask = blocks[i](torch.cat((w0, w1, warp(f0, flow[:, :2]), warp(f1, flow[:, 2:4]), timestep, mask), 1), flow, sc)
                flow = flow + fd
            w0, w1 = warp(img0, flow[:, :2]), warp(img1, flow[:, 2:4])
        m = torch.sigmoid(mask)
        return w0 * m + w1 * (1 - m)

class Wrap(nn.Module):
    """input [1, 7, H, W]: frame A (RGB 0..1), frame B, t (a plane); output [1, 3, H, W]"""
    def __init__(self, net, h, w):
        super().__init__(); self.net = net; self.h, self.w = h, w
        self.ph, self.pw = (32 - h % 32) % 32, (32 - w % 32) % 32
    def forward(self, x):
        x = F.pad(x, (0, self.pw, 0, self.ph), mode='replicate')
        t = x[:, 6:7]
        out = self.net(x[:, 0:3], x[:, 3:6], t)
        return out[:, :, :self.h, :self.w].clamp(0, 1)

state = torch.load(sys.argv[1], map_location='cpu', weights_only=True)   # tensors only, no code
state = {k.replace('module.', ''): v for k, v in state.items()}
net = IFNet(); missing, unexpected = net.load_state_dict(state, strict=False)
print('missing', missing, 'unexpected', unexpected)
net.eval()
m = Wrap(net, 240, 400).eval()   # the picture's first 400 x 240 (web/smooth.js)
with torch.no_grad():
    torch.onnx.export(m, torch.rand(1, 7, 240, 400), f'{sys.argv[2]}/rife417lite-400x240.onnx', input_names=['input'],
                      output_names=['output'], opset_version=17, dynamo=False)
print('exported')
