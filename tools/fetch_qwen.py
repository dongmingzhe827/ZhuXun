"""Fetch the optional generation model and verify it before installation."""
import hashlib
import os
from pathlib import Path
import tempfile
from urllib.request import urlopen


URL = ("https://huggingface.co/Qwen/Qwen2.5-0.5B-Instruct-GGUF/resolve/"
       "9217f5db79a29953eb74d5343926648285ec7e67/qwen2.5-0.5b-instruct-q4_k_m.gguf")
SHA256 = "74a4da8c9fdbcd15bd1f6d01d621410d31c6fc00986f5eb687824e7b93d7a9db"
SIZE = 491400032
MODEL = Path(__file__).resolve().parents[1] / "models" / "qwen.gguf"


def verify(reader, writer=None):
    digest = hashlib.sha256()
    size = 0
    while True:
        data = reader.read(1024 * 1024)
        if not data:
            break
        size += len(data)
        if size > SIZE:
            return False
        digest.update(data)
        if writer is not None:
            writer.write(data)
    return size == SIZE and digest.hexdigest() == SHA256


def install():
    MODEL.parent.mkdir(exist_ok=True)
    if MODEL.exists():
        with MODEL.open("rb") as existing:
            if verify(existing):
                print("Qwen 文件校验通过，无需下载。")
                return
        raise SystemExit("已有 models/qwen.gguf 与指定版本不符，请先移走该文件再重试。")
    print("从 Hugging Face 下载 Qwen2.5-0.5B-Instruct Q4_K_M，约 491 MB。", flush=True)
    temporary = None
    try:
        with urlopen(URL, timeout=90) as response:
            with tempfile.NamedTemporaryFile(dir=MODEL.parent, suffix=".part", delete=False) as output:
                temporary = Path(output.name)
                if not verify(response, output):
                    raise SystemExit("下载内容大小或 SHA-256 不符，已取消安装。")
        os.replace(temporary, MODEL)
    except OSError as exc:
        raise SystemExit(f"模型下载或写入失败（{exc}）。可先用 sh build-linux.sh lite。") from exc
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    print("已验证并安装 models/qwen.gguf。")


if __name__ == "__main__":
    install()
