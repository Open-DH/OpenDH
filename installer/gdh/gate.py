# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Strict compatibility gate.

Accept only if the probe matches exactly ONE embedded profile, that profile has
vehicle_proven == true (unless allow_unproven), and every component is READY:
every `exact` and `behaviour` dependency is present and equal to the matched
profile's fingerprint (or to the pinned hash when deps.exact is an object).
"""
from .bundle import deps_exact


def match_profiles(probe, profiles):
    """Profiles whose every fingerprint AND kernel release equal the reading."""
    hashes = probe.get("hashes", {})
    kernel = probe.get("kernel")
    out = []
    for prof in profiles:
        fp = prof["fingerprints"]
        if not kernel or kernel != prof.get("kernel_release"):
            continue
        if all(hashes.get(p) == h for p, h in fp.items()):
            out.append(prof)
    return out


def component_verdict(comp, probe, matched):
    hashes = probe.get("hashes", {})
    base = matched["fingerprints"]
    state, reasons = "READY", []
    rank = {"READY": 0, "REVIEW": 1, "UNKNOWN": 2, "ADAPT": 2}

    def worsen(new):
        if rank[new] > rank[state_box[0]]:
            state_box[0] = new
    state_box = [state]
    exact = deps_exact(comp)
    for p in sorted(exact):
        want = exact[p] or base.get(p)
        got = hashes.get(p)
        if want is None:
            worsen("UNKNOWN")
            reasons.append("exact dependency %s is not covered by the matched profile" % p)
        elif got is None:
            worsen("UNKNOWN")
            reasons.append("missing reading for exact dependency %s" % p)
        elif got != want:
            worsen("ADAPT")
            reasons.append("exact dependency %s differs from the supported build" % p)
    for p in sorted(comp.get("deps", {}).get("behaviour", [])):
        want = base.get(p)
        got = hashes.get(p)
        if want is None or got is None:
            worsen("UNKNOWN")
            reasons.append("no reading/profile entry for behaviour dependency %s" % p)
        elif got != want:
            worsen("REVIEW")
            reasons.append("behaviour dependency %s differs" % p)
    return {"verdict": state_box[0], "reasons": reasons}


def evaluate(profiles, components, probe, allow_unproven=False):
    """Return {ok, matched, reasons, components}.  ok only when the gate passes."""
    res = {"ok": False, "matched": [], "reasons": [], "components": {},
           "kernel": probe.get("kernel")}
    matched = match_profiles(probe, profiles)
    res["matched"] = [m["id"] for m in matched]
    if not matched:
        res["reasons"].append("no embedded profile matches this unit exactly (unsupported build)")
        return res
    if len(matched) > 1:
        res["reasons"].append("ambiguous: %d profiles match (%s); exactly one is required"
                              % (len(matched), ", ".join(res["matched"])))
        return res
    prof = matched[0]
    if not prof.get("vehicle_proven") and not allow_unproven:
        res["reasons"].append("profile %s is not vehicle-proven (development override: "
                              "--allow-unproven)" % prof["id"])
        return res
    if not prof.get("vehicle_proven"):
        res["reasons"].append("WARNING: profile %s is not vehicle-proven; --allow-unproven in effect"
                              % prof["id"])
    ok = True
    for c in components:
        v = component_verdict(c, probe, prof)
        res["components"][c["id"]] = v
        if v["verdict"] != "READY":
            ok = False
            res["reasons"].append("component %s is %s: %s" % (c["id"], v["verdict"], "; ".join(v["reasons"])))
    res["ok"] = ok
    return res
