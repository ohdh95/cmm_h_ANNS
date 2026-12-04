import json
from pathlib import Path


def save(path, data):
    path = Path(path)
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + '\n')


def need(test, message):
    if not test:
        raise ValueError(message)
