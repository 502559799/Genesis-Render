"""Read-only, per-plan Studio CLI discovery and credit estimates. Never start a job."""
from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
import re
import subprocess
from typing import NamedTuple

if __package__:
    from . import genesis_asset_hub as hub
else:
    import genesis_asset_hub as hub


_LABELS = {"image": "Image", "3d": "3D"}
_DEFAULTS = {"image": "gpt-image-2.image_gen", "3d": "tripo3d.model_gen"}
_RIG = "tripo3d.rigging"  # --rig selects this independently of --capability.
_ID = r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,95}"
_ROW = re.compile(rf"({_ID})\s+v([\w.-]*)\s+(\d+|\?|None|N/A)\s+credits\b")
_UNSUPPORTED = re.compile(
    r"^(?:unsupported|not supported|not implemented)$"
    r"|(?:unknown|unrecognized|unsupported|invalid|no such) (?:sub[- ]?)?(?:command|choice|argument|option)"
    r"|(?:quota|capabilities).{0,25}(?:not supported|not implemented|unsupported)", re.I
)
_ADVICE = {
    "not_configured": "Not configured. Set up a local Asset Hub provider CLI or disable external generation.",
    "auth": "Provider authentication failed. Sign in to the local CLI and check project access.",
    "timeout": "Provider timed out. Check job status and charges before submitting another request.",
    "cli_timeout": "Local CLI time limit reached. The provider may still be processing the task.",
    "quota": "Insufficient provider credits. Reduce the plan or replenish the available balance.",
    "budget": "Check the model price and per-task credit limit, or select a cheaper model.",
    "invalid_png": "External image is not a valid PNG. Check the output format and resolution.",
    "sheet_layout": "Cannot reliably separate the requested poses. Check the pose count and clear gaps.",
    "provider": "Check the local provider CLI, job status and charges before submitting another request.",
}


def failure_message(result) -> str:
    """Only a known error code may influence the editor's error text."""
    code = result.get("error_code") if isinstance(result, dict) else None
    return _ADVICE.get(code, _ADVICE["provider"]) if isinstance(code, str) else _ADVICE["provider"]


class _Listing(NamedTuple):
    version: str
    cost: int | None


@dataclass
class _Account:
    available: int | None = None
    prices: dict[str, _Listing] | None = None
    error: str = ""
    planned: int = 0
    cap: int = 0
    selected: dict[str, _Listing | None] = field(default_factory=dict)


@dataclass(frozen=True)
class _Route:
    command: tuple[str, ...] = field(repr=False)
    capability: str
    configured_limit: int
    limit: int


def _query(command, action):
    """Only an explicitly unsupported inspection command permits an offline estimate."""
    proc = subprocess.run([*command, action], stdin=subprocess.DEVNULL, capture_output=True,
                          text=True, encoding="utf-8", errors="replace", timeout=15)
    text = (proc.stdout or "").strip()
    if proc.returncode:
        diagnostic = (proc.stderr or text).strip()
        # argparse lists unrelated commands (often including "login") in usage.
        if proc.returncode == 2 and (not diagnostic or _UNSUPPORTED.search(diagnostic)):
            return None
        code = hub._provider_error_code(diagnostic)
        if code in ("auth", "timeout"):
            raise hub._ProviderError(code)
        if _UNSUPPORTED.search(diagnostic):
            return None
        raise hub._ProviderError(code)
    if text.startswith("{"):
        data = json.loads(text)
        if data.get("ok", True) is not True or "error" in data:
            if _UNSUPPORTED.search(str(data.get("error", ""))):
                return None
            raise hub._ProviderError(hub._provider_error_code(data))
        if action == "quota" and type(data.get("available")) is int and data["available"] >= 0:
            return data["available"]
    elif action == "capabilities":
        prices = {}
        for line in text.splitlines():
            match = _ROW.match(line.strip())
            if not match:
                continue
            name, version, cost = match.groups()
            value = _Listing(version, int(cost) if cost.isdecimal() else None)
            if name in prices and prices[name] != value:
                raise hub._ProviderError("provider")
            prices[name] = value
        if prices:
            return prices
    # Malformed responses and authentication errors aren't legacy CLI support.
    raise hub._ProviderError(hub._provider_error_code(text))


def _inspect(command) -> _Account:
    account = _Account()
    try:
        account.available = _query(command, "quota")
        account.prices = _query(command, "capabilities")
    except Exception as exc:
        account.error = hub._provider_error_code(exc)
    return account


def _route(kind, accounts) -> _Route:
    try:
        cfg = hub._load_external_provider_cfg(kind)
        if (not cfg or not isinstance(cfg.get("cmd"), list) or not cfg["cmd"]
                or not all(isinstance(arg, str) and arg for arg in cfg["cmd"])):
            raise hub._ProviderError("not_configured")
        command = tuple(cfg["cmd"])
        ceiling = hub.PROVIDER_CREDIT_LIMITS[kind]
        limit = hub._provider_credit_limit(kind, cfg, ceiling)
        capability = cfg.get("capability", "").strip()
        if capability and not re.fullmatch(_ID, capability):
            raise hub._ProviderError("not_configured")
        if command not in accounts:
            accounts[command] = _inspect(command)
        # Never force an AI Studio flag on a legacy CLI with its own default.
        if not capability and accounts[command].prices is not None:
            capability = _DEFAULTS[kind]
        return _Route(command, capability, cfg.get("max_credits", ceiling), limit)
    except Exception as exc:
        raise ValueError(f"{_LABELS[kind]} CLI: {_ADVICE[hub._provider_error_code(exc)]}") from None


def _balance(account):
    return "unknown" if account.available is None else f"{account.available} credits"


def describe() -> str:
    """Summarize both routes, omitting commands, arbitrary display names and raw diagnostics."""
    lines, accounts = [], {}
    image_command = None
    for kind, label in _LABELS.items():
        try:
            route = _route(kind, accounts)
        except ValueError as exc:
            lines.append(str(exc))
            continue
        account = accounts[route.command]
        shared = " (shared with Image)" if route.command == image_command else ""
        if kind == "image":
            image_command = route.command
        lines.append(f"{label} CLI: {route.capability or 'CLI default'}; limit {route.limit} credits/task; "
                     f"available: {_balance(account)}{shared}")
        if account.error:
            lines.append("  " + _ADVICE[account.error])
        elif account.prices is None:
            lines.append("  Pricing unavailable; estimates use the per-task limit.")
        else:
            suffixes = (".image_gen",) if kind == "image" else (".model_gen", ".rigging")
            for name, listing in sorted(account.prices.items()):
                if name == route.capability or name.endswith(suffixes):
                    lines.append(f"  {name}: {listing.cost if listing.cost is not None else '?'} credits")
            if route.capability not in account.prices:
                lines.append("  Selected capability is not available.")
    return "\n".join(lines)


def _relative(path):
    return (isinstance(path, str) and path.isprintable() and ":" not in path and "\\" not in path
            and all(part not in ("", ".", "..") for part in path.split("/")))


def _validate(items):
    if not isinstance(items, list):
        raise ValueError("Expected a list of external assets.")
    seen = set()
    for item in items:
        if (not isinstance(item, dict) or item.get("kind") not in ("model", "sprite", "background")
                or not _relative(item.get("path")) or item["path"].casefold() in seen
                or not isinstance(item.get("prompt"), str) or not item["prompt"].strip()
                or type(item.get("rig", False)) is not bool
                or (item["kind"] != "model" and (item.get("rig") or "image" in item))
                or ("image" in item and not _relative(item["image"]))):
            raise ValueError("Invalid external asset request or duplicate path.")
        seen.add(item["path"].casefold())


def quote(items) -> dict:
    """Quote only external jobs. Calls contain per-job caps, not per-file totals."""
    _validate(items)
    routes, accounts, calls = {}, {}, {}
    lines = ["External generation (credits)"]
    total = upper = 0
    estimated = False
    for item in items:
        kind = "3d" if item["kind"] == "model" else "image"
        if kind not in routes:
            routes[kind] = _route(kind, accounts)
        route = routes[kind]
        account = accounts[route.command]
        if account.error:
            raise ValueError(f"{_LABELS[kind]} CLI: {_ADVICE[account.error]}")
        names = [route.capability]
        if item.get("rig"):
            names.append(_RIG)
        prices = account.prices
        if prices is not None and any(name not in prices for name in names):
            raise ValueError(f"{_LABELS[kind]} CLI: requested capability unavailable. Check the model or rigging.")
        account.selected.update({name: (prices or {}).get(name) for name in names})
        costs = [prices[name].cost if prices is not None else None for name in names]
        for name, cost in zip(names, costs):
            if cost is not None and cost > route.limit:
                raise ValueError(f"{_LABELS[kind]} CLI: {name} costs {cost} credits; limit {route.limit}. "
                                 + _ADVICE["budget"])
        unknown = None in costs
        estimated |= unknown
        amounts = [route.limit if cost is None else cost for cost in costs]
        subtotal = sum(amounts)
        # Both jobs receive the SAME positive integer --max-credits, even if
        # their listed prices differ. Never add the two prices into this flag.
        per_job = max(1, *amounts)
        cap = per_job * len(names)
        path = item["path"]
        calls[path] = {"capability": route.capability, "max_credits": per_job}
        detail = " + ".join(f"{name or 'CLI default'} ({cost if cost is not None else 'limit ' + str(route.limit)})"
                            for name, cost in zip(names, costs))
        reference = f" from {item['image']}" if item.get("image") else ""
        lines.append(f"{path}{reference}: {detail}; {'estimate' if unknown else 'quote'} {subtotal}; "
                     f"spending cap {cap} ({len(names)} x {per_job})")
        total += subtotal
        upper += cap
        account.planned += subtotal
        account.cap += cap

    for command, account in accounts.items():
        label = " + ".join(_LABELS[k] for k, route in routes.items() if route.command == command)
        if account.available is not None and account.planned > account.available:
            raise ValueError(f"{label} CLI: {_ADVICE['quota']} Required: {account.planned}; "
                             f"available: {_balance(account)}.")
        lines.append(f"{label} CLI available: {_balance(account)}; planned: {account.planned}")
        if account.available is not None and account.cap > account.available:
            lines.append(f"  Spending cap exceeds this balance by {account.cap - account.available} credits. "
                         "A price increase could interrupt generation.")
    lines.append(f"Total {'estimate' if estimated else 'quote'}: {total} credits; spending cap: {upper} credits")
    # A balance refresh, item order or a different prompt must not change the
    # configuration digest. The actual command is never exposed to the editor.
    settings = {kind: [route.command, route.capability, route.configured_limit, route.limit,
                       accounts[route.command].selected] for kind, route in routes.items()}
    fingerprint = hashlib.sha256(json.dumps(settings, sort_keys=True).encode()).hexdigest()
    return {"text": "\n".join(lines), "calls": calls, "fingerprint": fingerprint}
