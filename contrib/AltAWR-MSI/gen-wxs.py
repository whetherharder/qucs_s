#!/usr/bin/env python3
"""Generate WiX sources for the Qucs-S AltAWR MSI — ONE installer, both roles.

The input is an assembled qucs-suite bundle tree (bin/, lib/, share/, misc/)
with the same layout upstream's Inno Setup script
(contrib/InnoSetup/qucs.iss) packages: bin/ holds qucs-s.exe, the helper
tools, the Qt6 + MinGW runtime DLLs and (added by this fork) the statically
linked altawr-worker.exe; lib/ and share/ hold the simulators' data
(ngspice, qucs-s libraries/examples/translations); misc/ holds icons and
links. This generator walks that tree and emits single-file WiX sources:

  msi.wxs   WiX v4 syntax — the real artifact, built on Windows with the
            `wix build` dotnet tool (VM). Includes the standard
            WixUI_InstallDir wizard (welcome -> folder -> install -> finish)
            and MediaTemplate/EmbedCab, so a plain double-click install is
            the full next-next-finish flow.
  gate.wxs  WiX v3-compatible syntax with no UI authoring — built on Linux
            by msitools' `wixl` as the cross-platform lint gate (wixl has
            no UI extension support, no MediaTemplate, no RemoveFolder
            directory reference, no Component/@Feature — the gate flavor
            omits those; the differences are documented in README.md).

Role split (user requirement: one MSI installs both master and slave):

  Feature Master  = the whole qucs-suite payload: qucs-s.exe, helper tools,
                    simulators, Qt runtime (this IS the qucs-s GUI master).
  Feature Slave   = bin/altawr-worker.exe, the statically linked multinode
                    worker daemon (cross-built or MSYS2-built from the
                    altawr core).

Both features are Level 1: the default install deploys both roles;
msiexec ADDLOCAL/REMOVE or the wizard's feature page can deselect them.

Component GUIDs: WiX4 (the real build) derives stable GUIDs from the
component keypath — required for MajorUpgrade. wixl generates random GUIDs
in the gate build; the gate MSI is evidence only, never shipped.

File/@Source paths are RELATIVE to the bundle tree root: run the builder
(wixl on Linux, `wix build` on the VM) with the bundle root as the working
directory and the generated .wxs inside it — build-msi.sh does exactly
that; lint-linux.sh mirrors the layout.

Usage:
  gen-wxs.py --root <qucs-suite tree> --out <dir> [--flavor msi|gate|all]
             [--version 26.1.99] [--drop-scope]
"""
import argparse
import hashlib
import os
import re
import sys
from xml.sax.saxutils import escape, quoteattr

PAYLOAD_DIRS = ("bin", "lib", "share", "misc")

UPGRADE_CODE_DEFAULT = "4fef2607-6474-4461-9137-6d001af38079"
PRODUCT_NAME = "Qucs-S AltAWR"
MANUFACTURER = "AltAWR project (Qucs-S fork)"
INSTALL_DIR_NAME = "Qucs-S AltAWR"
HELP_LINK = "https://github.com/whetherharder/qucs_s"
DOWNGRADE_MSG = ("A newer version of [ProductName] is already installed. "
                 "Uninstall it first.")

_id_seen = {}


def mk_id(prefix, raw, maxlen=68):
    """Stable, unique, WiX-legal identifier: prefix + sanitized + hash."""
    base = re.sub(r"[^A-Za-z0-9_.]", "_", raw).strip("._") or "x"
    suffix = hashlib.md5(raw.encode("utf-8", "surrogateescape")).hexdigest()[:8]
    room = maxlen - len(prefix) - len(suffix) - 2
    ident = "%s.%s.%s" % (prefix, base[:room], suffix)
    if ident in _id_seen:
        raise RuntimeError("identifier collision: " + ident)
    _id_seen[ident] = True
    return ident


def q(value):
    return quoteattr(value)


def children_of(dirs):
    """{parent_rel: [child_rel, ...]} for payload directory paths."""
    kids = {}
    for rel in dirs:
        if rel == "":
            continue
        parent = "/".join(rel.split("/")[:-1])
        kids.setdefault(parent, []).append(rel)
    for v in kids.values():
        v.sort()
    return kids


def walk_dirs(root):
    """Yield (relpath, filelist) for every directory under root's payload
    dirs, relpath using '/' separators ('' = the payload root)."""
    result = []
    for top in PAYLOAD_DIRS:
        top_abs = os.path.join(root, top)
        if not os.path.isdir(top_abs):
            continue
        for cur, dirs, files in os.walk(top_abs):
            dirs.sort()
            rel = os.path.relpath(cur, root).replace(os.sep, "/")
            result.append((rel, sorted(f for f in files if not f.startswith("."))))
    return result


def dir_id(rel):
    return mk_id("D", "dir:" + rel)


def build_tree(root, worker_name):
    """Returns: dirs {relpath: id} ('' = INSTALLFOLDER) and the flat list of
    component dicts."""
    dirs = {"": "INSTALLFOLDER"}
    comps = []
    for rel, files in walk_dirs(root):
        parts = rel.split("/")
        for i in range(1, len(parts) + 1):
            sub = "/".join(parts[:i])
            if sub not in dirs:
                dirs[sub] = dir_id(sub)
        for fname in files:
            feature = ("Slave" if fname.lower() == worker_name.lower()
                       and parts[0] == "bin" else "Master")
            comp_key = "comp:" + rel + "/" + fname
            comps.append({
                "comp": mk_id("cmp", comp_key),
                "file": mk_id("fil", "file:" + rel + "/" + fname),
                "dir": dirs[rel],
                "name": fname,
                "source": rel.replace("/", os.sep) + os.sep + fname,
                "feature": feature,
            })
    return dirs, comps


def shortcut_components(out, indent, remove_folder):
    """The two Start-menu shortcut components (one per role feature).
    Each carries an HKCU registry value as its keypath, as MSI shortcuts
    cannot be keypaths."""
    a = out.append
    pad, pad1, pad2 = indent, indent + "  ", indent + "    "
    rmf = ""
    if remove_folder:
        rmf = (pad2 + '<RemoveFolder Id="rm.%s" Directory="ShortcutFolder" '
               'On="uninstall"/>')
    a(pad + '<Component Id="cmp.StartMenuMaster"%s>' % GUID_ATTR)
    a(pad1 + '<RegistryValue Root="HKCU" Key="Software\\AltAWR\\QucsS" '
      'Name="MasterShortcuts" Type="integer" Value="1" KeyPath="yes"/>')
    a(pad1 + '<Shortcut Id="sc.qucsS" Directory="ShortcutFolder" '
      'Name="Qucs-S Simulator" Target="[INSTALLFOLDER]bin\\qucs-s.exe" '
      'WorkingDirectory="INSTALLFOLDER" Icon="qucs.ico" IconIndex="0"/>')
    if remove_folder:
        a(rmf % "ShortcutFolderM")
    a(pad + '</Component>')
    a(pad + '<Component Id="cmp.StartMenuSlave"%s>' % GUID_ATTR)
    a(pad1 + '<RegistryValue Root="HKCU" Key="Software\\AltAWR\\QucsS" '
      'Name="SlaveShortcuts" Type="integer" Value="1" KeyPath="yes"/>')
    a(pad1 + '<Shortcut Id="sc.worker" Directory="ShortcutFolder" '
      'Name="AltAWR Worker" Target="[INSTALLFOLDER]bin\\altawr-worker.exe" '
      'WorkingDirectory="INSTALLFOLDER"/>')
    if remove_folder:
        a(rmf % "ShortcutFolderS")
    a(pad + '</Component>')


def payload_tree(out, dirs, comps, kids, guid_attr="", remove_folder=False,
                 indent="        "):
    """Recursively emit the nested payload Directory elements, each holding
    its file components; at the INSTALLFOLDER level also the two shortcut
    components. `indent` = indentation of INSTALLFOLDER's children."""
    a = out.append
    comps_by_dir = {}
    for c in comps:
        comps_by_dir.setdefault(c["dir"], []).append(c)

    def emit_rel(rel, ind):
        pad_dir, pad_ch, pad_f = ind, ind + "  ", ind + "    "
        a(pad_dir + '<Directory Id=%s Name=%s>' %
          (q(dirs[rel]), q(os.path.basename(rel))))
        for kid in kids.get(rel, []):
            emit_rel(kid, ind + "  ")
        for c in comps_by_dir.get(dirs[rel], []):
            a(pad_ch + '<Component Id=%s%s>' % (q(c["comp"]), guid_attr))
            a(pad_f + '<File Id=%s Name=%s Source=%s KeyPath="yes"/>' %
              (q(c["file"]), q(c["name"]), q(c["source"])))
            a(pad_ch + '</Component>')
        a(pad_dir + '</Directory>')

    for kid in kids.get("", []):
        emit_rel(kid, indent)
    shortcut_components(out, indent, remove_folder)


GUID_ATTR = ""  # set per flavor in emit_*


# ---------------------------------------------------------------- gate (v3)

def emit_gate(args, dirs, comps, kids):
    global GUID_ATTR
    GUID_ATTR = ' Guid="*"'
    out = []
    a = out.append
    a('<?xml version="1.0" encoding="utf-8"?>')
    a('<!-- GENERATED by gen-wxs.py (gate flavor: WiX v3-compatible syntax '
      'for msitools wixl on Linux). Do not edit. -->')
    a('<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi">')
    a('  <Product Id="*" Name=%s Language="1033" Codepage="1252" '
      'Version=%s Manufacturer=%s UpgradeCode=%s>' %
      (q(args.product_name), q(args.version), q(args.manufacturer),
       q(args.upgrade_code)))
    a('    <Package InstallerVersion="500" Compressed="yes" Languages="1033"/>')
    a('    <Media Id="1" Cabinet="qucsaltawr.cab" EmbedCab="yes"/>')
    a('    <Property Id="ALLUSERS" Value="1"/>')
    a('    <MajorUpgrade AllowSameVersionUpgrades="yes" '
      'DowngradeErrorMessage=%s/>' % q(DOWNGRADE_MSG))
    icon_src = os.path.join(args.root, "misc", "qucs.ico")
    if os.path.exists(icon_src):
        a('    <Icon Id="qucs.ico" SourceFile=%s/>' %
          q(os.path.abspath(icon_src)))
        a('    <Property Id="ARPPRODUCTICON" Value="qucs.ico"/>')
    a('    <Property Id="ARPHELPLINK" Value=%s/>' % q(HELP_LINK))
    a('    <Property Id="ARPINSTALLLOCATION" Value="INSTALLFOLDER"/>')
    a('    <Directory Id="TARGETDIR" Name="SourceDir">')
    a('      <Directory Id="ProgramFiles64Folder">')
    a('        <Directory Id="INSTALLFOLDER" Name=%s>' %
      q(args.install_dir_name))
    # wixl: no RemoveFolder/@Directory support and no Component/@Feature —
    # shortcut-folder cleanup is authored in the real msi.wxs flavor only;
    # feature wiring is ComponentRef-only (below).
    payload_tree(out, dirs, comps, kids, guid_attr=GUID_ATTR,
                 remove_folder=False, indent="          ")
    a('        </Directory>')
    a('      </Directory>')
    a('      <Directory Id="ProgramMenuFolder">')
    a('        <Directory Id="ShortcutFolder" Name=%s/>' %
      q(args.install_dir_name))
    a('      </Directory>')
    a('    </Directory>')
    a('    <Feature Id="Master" Title="Qucs-S suite (master)" '
      'Description="Qucs-S GUI, helper tools, simulators, Qt runtime." '
      'Level="1">')
    for c in comps:
        if c["feature"] == "Master":
            a('      <ComponentRef Id=%s/>' % q(c["comp"]))
    a('      <ComponentRef Id="cmp.StartMenuMaster"/>')
    a('    </Feature>')
    a('    <Feature Id="Slave" Title="AltAWR worker (slave)" '
      'Description="Statically linked multinode worker daemon '
      '(altawr-worker.exe)." Level="1">')
    for c in comps:
        if c["feature"] == "Slave":
            a('      <ComponentRef Id=%s/>' % q(c["comp"]))
    a('      <ComponentRef Id="cmp.StartMenuSlave"/>')
    a('    </Feature>')
    a('  </Product>')
    a('</Wix>')
    return "\n".join(out) + "\n"


# ------------------------------------------------------------------ msi (v4)

def emit_msi(args, dirs, comps, kids, icon_source):
    global GUID_ATTR
    GUID_ATTR = ""
    out = []
    a = out.append
    a('<?xml version="1.0" encoding="utf-8"?>')
    a('<!-- GENERATED by gen-wxs.py (msi flavor: WiX v4 syntax, built with '
      '`wix build` on Windows). Do not edit. -->')
    # WiX v4+: the WixUI dialog sets are not referenceable symbols (a v3-style
    # <UIRef Id="WixUI_InstallDir"/> fails with WIX0094 "inaccessible due to its
    # protection level"); the UI extension is used through its own element.
    # Namespace of the PINNED WixToolset.UI.wixext 4.0.x is .../v4/wxs/ui (later
    # WiX lines renamed it to .../v4/wixui).
    a('<Wix xmlns="http://wixtoolset.org/schemas/v4/wxs" '
      'xmlns:ui="http://wixtoolset.org/schemas/v4/wxs/ui">')
    scope = ' Scope="perMachine"' if not args.drop_scope else ""
    a('  <Package Name=%s Manufacturer=%s Version=%s UpgradeCode=%s '
      'Language="1033" Codepage="1252" InstallerVersion="500" '
      'Compressed="yes"%s>' %
      (q(args.product_name), q(args.manufacturer), q(args.version),
       q(args.upgrade_code), scope))
    a('    <SummaryInformation Description="Qucs-S fork with the AltAWR '
      'bridge: one installer installs both the qucs-s GUI (master) and the '
      'altawr-worker daemon (slave)."/>')
    a('    <MajorUpgrade AllowSameVersionUpgrades="yes" '
      'DowngradeErrorMessage=%s/>' % q(DOWNGRADE_MSG))
    a('    <MediaTemplate EmbedCab="yes"/>')
    if icon_source:
        a('    <Icon Id="qucs.ico" SourceFile=%s/>' % q(icon_source))
        a('    <Property Id="ARPPRODUCTICON" Value="qucs.ico"/>')
    a('    <Property Id="ARPHELPLINK" Value=%s/>' % q(HELP_LINK))
    a('    <ui:WixUI Id="WixUI_InstallDir" InstallDirectory="INSTALLFOLDER"/>')
    # the WixUI dialog set ships a built-in sample RTF; without this the
    # wizard's license page shows Lorem Ipsum. misc/gpl.rtf is part of the
    # upstream misc payload (contrib/InnoSetup/misc).
    if icon_source:
        # WiX v4: the license RTF is a WixVariable consumed by the UI
        # extension (the v4 ui: namespace has no WixUILicenseRtf element
        # - WIX0005); the value resolves against the wix build CWD,
        # which is the bundle root where misc\ lives.
        a('    <WixVariable Id="WixUILicenseRtf" Value="misc/gpl.rtf"/>')
    a('    <Property Id="ARPINSTALLLOCATION" Value="INSTALLFOLDER"/>')
    a('    <StandardDirectory Id="ProgramFiles64Folder">')
    a('      <Directory Id="INSTALLFOLDER" Name=%s>' %
      q(args.install_dir_name))
    payload_tree(out, dirs, comps, kids, guid_attr=GUID_ATTR,
                 remove_folder=True, indent="        ")
    a('      </Directory>')
    a('    </StandardDirectory>')
    a('    <StandardDirectory Id="ProgramMenuFolder">')
    a('      <Directory Id="ShortcutFolder" Name=%s/>' %
      q(args.install_dir_name))
    a('    </StandardDirectory>')
    a('    <Feature Id="Master" Title="Qucs-S suite (master)" '
      'Description="Qucs-S GUI, helper tools, simulators, Qt runtime." '
      'Level="1" AllowAbsent="yes">')
    for c in comps:
        if c["feature"] == "Master":
            a('      <ComponentRef Id=%s/>' % q(c["comp"]))
    a('      <ComponentRef Id="cmp.StartMenuMaster"/>')
    a('    </Feature>')
    a('    <Feature Id="Slave" Title="AltAWR worker (slave)" '
      'Description="Statically linked multinode worker daemon '
      '(altawr-worker.exe)." Level="1" AllowAbsent="yes">')
    for c in comps:
        if c["feature"] == "Slave":
            a('      <ComponentRef Id=%s/>' % q(c["comp"]))
    a('      <ComponentRef Id="cmp.StartMenuSlave"/>')
    a('    </Feature>')
    a('  </Package>')
    a('</Wix>')
    return "\n".join(out) + "\n"


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", required=True,
                   help="assembled qucs-suite bundle tree")
    p.add_argument("--out", required=True, help="output directory")
    p.add_argument("--flavor", default="all",
                   choices=("all", "msi", "gate"))
    p.add_argument("--version", default="26.1.99",
                   help="MSI ProductVersion (numeric x.y.z)")
    p.add_argument("--product-name", default=PRODUCT_NAME)
    p.add_argument("--manufacturer", default=MANUFACTURER)
    p.add_argument("--install-dir-name", default=INSTALL_DIR_NAME)
    p.add_argument("--upgrade-code", default=UPGRADE_CODE_DEFAULT)
    p.add_argument("--worker-name", default="altawr-worker.exe")
    p.add_argument("--drop-scope", action="store_true",
                   help="omit Package/@Scope (fallback for old wix builds)")
    args = p.parse_args(argv)

    root = os.path.abspath(args.root)
    if not os.path.isdir(root):
        sys.exit("gen-wxs: bundle tree not found: " + root)
    if not os.path.isdir(os.path.join(root, "bin")):
        sys.exit("gen-wxs: no bin/ under " + root)
    worker_path = os.path.join(root, "bin", args.worker_name)
    if not os.path.isfile(worker_path):
        sys.exit("gen-wxs: worker binary missing: " + worker_path)

    dirs, comps = build_tree(root, args.worker_name)
    kids = children_of(dirs)
    if not any(c["feature"] == "Slave" for c in comps):
        sys.exit("gen-wxs: no Slave feature components")

    os.makedirs(args.out, exist_ok=True)
    icon_src = None
    abs_icon = os.path.join(root, "misc", "qucs.ico")
    if os.path.exists(abs_icon):
        icon_src = os.path.abspath(abs_icon)

    written = []
    if args.flavor in ("all", "gate"):
        path = os.path.join(args.out, "gate.wxs")
        with open(path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(emit_gate(args, dirs, comps, kids))
        written.append(path)
    if args.flavor in ("all", "msi"):
        path = os.path.join(args.out, "msi.wxs")
        with open(path, "w", encoding="utf-8", newline="\r\n") as fh:
            fh.write(emit_msi(args, dirs, comps, kids, icon_src))
        written.append(path)

    n_master = sum(1 for c in comps if c["feature"] == "Master")
    n_slave = sum(1 for c in comps if c["feature"] == "Slave")
    print("gen-wxs: %d components (%d master, %d slave, %d dirs) -> %s"
          % (len(comps), n_master, n_slave, len(dirs), ", ".join(written)))


if __name__ == "__main__":
    main()
