"""Pack a trusted DINOv2 ViT-S/14 checkpoint for the CPU inference engine.
Only the exporter needs Python, torch and numpy. Run from any directory.
"""
import argparse
import hashlib
from pathlib import Path
import torch
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("checkpoint", type=Path)
args = parser.parse_args()
torch.set_num_threads(4)
sha = hashlib.sha256(args.checkpoint.read_bytes()).hexdigest()
if sha != "b938bf1bc15cd2ec0feacfe3a1bb553fe8ea9ca46a7e1d8d00217f29aef60cd9":
    raise SystemExit("Expected the ViT-S/14 pretrained checkpoint recorded in models/NOTICE.txt")
d = torch.load(args.checkpoint, map_location="cpu", weights_only=True)
out = ROOT / "models/vits14.f32"
out.parent.mkdir(exist_ok=True)
w = d["patch_embed.proj.weight"].permute(0,2,3,1).reshape(384,-1)
b = d["patch_embed.proj.bias"]
pos = d["pos_embed"]
grid = F.interpolate(pos[:,1:].reshape(1,37,37,384).permute(0,3,1,2),
                     scale_factor=(16.1/37,16.1/37),mode="bicubic",align_corners=False)
positions = torch.cat((d["cls_token"]+pos[:,:1],grid.permute(0,2,3,1).reshape(1,256,384)),dim=1)
def emit(t):
    f.write(t.contiguous().numpy().astype("<f4",copy=False).tobytes())
def matrix(t):
    # Adjacent blocks contain sixteen output channels for the AVX2 microkernel.
    emit(t.reshape(-1,16,t.shape[1]).permute(0,2,1))
def affine(prefix):
    emit(d[prefix+".weight"])
    emit(d[prefix+".bias"])
def dense(prefix):
    matrix(d[prefix+".weight"])
    emit(d[prefix+".bias"])
with out.open("wb") as f:
    f.write(b"DINO14V1")
    emit(positions)
    matrix(w)
    emit(b)
    for i in range(12):
        a = f"blocks.{i}."
        affine(a+"norm1")
        dense(a+"attn.qkv")
        dense(a+"attn.proj")
        emit(d[a+"ls1.gamma"])
        affine(a+"norm2")
        dense(a+"mlp.fc1")
        dense(a+"mlp.fc2")
        emit(d[a+"ls2.gamma"])
    affine("norm")

# Independent PyTorch execution on a deterministic pixel ramp for numeric QA.
def ln(x,name):
    return F.layer_norm(x,(384,),d[name+".weight"],d[name+".bias"],1e-6)
def fc(x,name):
    return F.linear(x,d[name+".weight"],d[name+".bias"])
x=(torch.arange(256*588)%251).float().reshape(256,588)/83-1.5
x=torch.cat((torch.zeros(1,384),F.linear(x,w,b)),dim=0)+positions[0]
for i in range(12):
    a=f"blocks.{i}."
    q,k,v=fc(ln(x,a+"norm1"),a+"attn.qkv").reshape(257,3,6,64).permute(1,2,0,3)
    val=F.scaled_dot_product_attention(q,k,v).transpose(0,1).reshape(257,384)
    x=x+fc(val,a+"attn.proj")*d[a+"ls1.gamma"]
    x=x+fc(F.gelu(fc(ln(x,a+"norm2"),a+"mlp.fc1")),a+"mlp.fc2")*d[a+"ls2.gamma"]
reference=F.normalize(ln(x,"norm")[0],dim=0)
(ROOT/"tests/reference.f32").write_bytes(reference.numpy().astype("<f4").tobytes())
print("Weights",out.stat().st_size,"bytes",hashlib.sha256(out.read_bytes()).hexdigest())
