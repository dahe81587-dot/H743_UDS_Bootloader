"""离线汇总jsonl：帮助把阶段、UDS请求、CAN拆帧与结果对应起来。"""
import argparse
import collections
import json
import sys
from pathlib import Path


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    requests, frames, stages, outcomes = collections.Counter(), collections.Counter(), [], []
    pending, blocks, transferred = 0, 0, 0
    with args.log.open(encoding="utf-8") as file:
        for line in file:
            item = json.loads(line)
            kind = item["kind"]
            if kind == "uds" and item["direction"] == "tx":
                requests[item["data"].split()[0].upper()] += 1
            elif kind == "can":
                first = bytes.fromhex(item["data"])
                pci = (first[0] >> 4) if first else -1
                frames[f"{item['direction']}:{('SF','FF','CF','FC')[pci] if 0 <= pci <= 3 else '其他'}"] += 1
            elif kind == "pending":
                pending += 1
            elif kind == "block":
                blocks += 1
                transferred += item["length"]
            elif kind == "stage":
                stages.append({"elapsed_s": item["elapsed_s"], "name": item["name"]})
            elif kind in ("result", "failure"):
                outcomes.append(item)
    print(json.dumps({"log": str(args.log.resolve()), "uds_request_sid_counts": dict(requests),
                      "can_frame_counts": dict(frames), "response_pending_count": pending,
                      "acknowledged_blocks": blocks, "acknowledged_image_bytes": transferred,
                      "stages": stages, "outcomes": outcomes}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
