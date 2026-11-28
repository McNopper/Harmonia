"""Compare native display-RGB images without registration or exposure normalization."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

from compare_renders import compute_ssim


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("output_prefix", type=Path)
    args = parser.parse_args()

    reference_image = Image.open(args.reference).convert("RGB")
    candidate_image = Image.open(args.candidate).convert("RGB")
    if reference_image.size != candidate_image.size:
        parser.error(
            f"native size mismatch: reference={reference_image.size}, "
            f"candidate={candidate_image.size}; resize outside the comparison only for a labeled preview"
        )

    reference = np.asarray(reference_image, dtype=np.float64) / 255.0
    candidate = np.asarray(candidate_image, dtype=np.float64) / 255.0
    difference = np.abs(reference - candidate)
    metrics = {
        "reference": str(args.reference),
        "candidate": str(args.candidate),
        "width": reference_image.width,
        "height": reference_image.height,
        "registration": "none",
        "exposure_normalization": "none",
        "representation": "encoded display RGB as published/rendered",
        "ssim": compute_ssim(reference, candidate, tonemap_fn=lambda x: x),
        "mae_255": float(difference.mean() * 255.0),
        "mean_abs_per_channel_255": (difference.mean(axis=(0, 1)) * 255.0).tolist(),
    }
    args.output_prefix.parent.mkdir(parents=True, exist_ok=True)
    args.output_prefix.with_suffix(".json").write_text(
        json.dumps(metrics, indent=2) + "\n", encoding="utf-8"
    )

    # Review products only. Metrics always use the untouched native arrays.
    side = Image.new("RGB", (reference_image.width * 2, reference_image.height))
    side.paste(reference_image, (0, 0))
    side.paste(candidate_image, (reference_image.width, 0))
    side.save(
        args.output_prefix.with_name(args.output_prefix.name + "_side_by_side").with_suffix(".jpg"),
        quality=94,
    )
    heat = np.clip(difference.mean(axis=2) * 4.0, 0.0, 1.0)
    Image.fromarray(np.rint(heat * 255.0).astype(np.uint8), mode="L").save(
        args.output_prefix.with_name(args.output_prefix.name + "_diff").with_suffix(".png")
    )
    print(json.dumps(metrics, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
