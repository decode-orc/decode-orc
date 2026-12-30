# CLI User Guide

## Overview

`orc-cli` is the command-line interface for Decode Orc, a cross-platform orchestration and processing framework for LaserDisc and tape decoding workflows. It provides a text-based interface for batch processing video projects defined in `.orcprj` files.

The CLI uses the same core processing library as the GUI (`orc-gui`), ensuring that project files created in the graphical interface can be executed unchanged via the command line, and vice versa.

## Key Features

- **Batch Processing**: Process complete DAG pipelines without user interaction
- **Automation**: Integrate into scripts and automated workflows
- **Reproducibility**: Execute the same project file consistently across runs
- **Progress Tracking**: Real-time progress updates during processing
- **Preview Images**: Write a stage's preview as a PNG, or an A/B comparison of two stages as an animated WebP
- **Flexible Logging**: Configurable logging levels and output destinations
- **Crash Reporting**: Automatic diagnostic bundle creation for troubleshooting

## Basic Usage

### Command Syntax

```bash
orc-cli <project-file> [options]
orc-cli plugins <subcommand> [options]
orc-cli stages <subcommand> [options]
orc-cli nodes <subcommand> <project> [options]
orc-cli tools <subcommand> <project> [options]
orc-cli preview <subcommand> <project> [options]
```

### Required Arguments

- `<project-file>`: Path to an Orc project file (`.orcprj`) — not needed by the
  `plugins` and `stages` subcommands, which do not run a pipeline. The `nodes`
  and `tools` subcommands name their project after the subcommand instead (see
  [Editing project nodes](#editing-project-nodes) and
  [Running stage tools](#running-stage-tools)).

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `--process` | Process the complete DAG pipeline (trigger all sink nodes) | Required with a project file |
| `--log-level LEVEL` | Set logging verbosity level | `info` |
| `--log-file FILE` | Write logs to specified file | None (console only) |
| `--log-out console\|file\|both` | Where log output is sent | `both` |
| `--safe-core-plugins` | Start with core plugins only: empties the plugin registry and ignores `ORC_STAGE_PLUGIN_PATHS` (see below) | Off |
| `--help`, `-h` | Display help message and exit | - |

### Log Levels

Available log levels (from most to least verbose):

- `trace`: Extremely detailed debugging information
- `debug`: Detailed debugging information
- `info`: General informational messages
- `warn`: Warning messages
- `error`: Error messages
- `critical`: Critical errors only
- `off`: Disable logging

### Log Destinations

`--log-out` selects where log records are written:

- `console`: console only — any `--log-file` is ignored
- `file`: log file only — nothing is written to the console
- `both` (default): console, plus the log file when `--log-file` is given

`file` and `both` only reach a file when `--log-file` is also given. Asking for
`--log-out file` without a log file leaves nothing to write to, so logging
falls back to the console and a warning is emitted rather than discarding the
log silently.

The default (`both` with no `--log-file`) is plain console logging, which is
the behaviour of earlier releases.

### Core plugins only

`--safe-core-plugins` is a recovery switch for a third-party plugin that stops
`orc-cli` from starting or running. It works with every command form,
including the `plugins`, `stages`, `nodes` and `tools` subcommands. It ignores
`ORC_STAGE_PLUGIN_PATHS` for this run and **writes an empty plugin registry**,
so the plugins you registered are removed, not only skipped for this run; add
or install them again afterwards. Core plugins are unaffected, because they
are discovered rather than registered.

## Examples

### Basic Processing

Process a project file with default settings:

```bash
orc-cli my-project.orcprj --process
```

### Detailed Logging

Enable debug logging for troubleshooting:

```bash
orc-cli my-project.orcprj --process --log-level debug
```

### Log to File

Save all log output to a file:

```bash
orc-cli my-project.orcprj --process --log-file processing.log
```

### Log to File Only

Keep the console clear and send every log record to the file instead:

```bash
orc-cli my-project.orcprj --process --log-file processing.log --log-out file
```

### Combined Options

Process with debug logging saved to file:

```bash
orc-cli my-project.orcprj --process --log-level debug --log-file debug.log
```

## Processing Workflow

When you run `orc-cli --process`, the following occurs:

1. **Project Loading**: The `.orcprj` file is loaded and validated
2. **DAG Construction**: The processing pipeline is built from the project definition
3. **Validation**: Input files and parameters are verified
4. **Sink Triggering**: All sink nodes in the DAG are triggered (see below)
5. **Progress Reporting**: Real-time progress updates are displayed (every 5%)
6. **Completion**: Exit code indicates success (0) or failure (non-zero)

### Several sinks

The pipeline is built once for all the project's sinks, and each stage runs
once however many sinks read it:

- **Sinks that share a stage run side by side.** For example, two video
  sinks after one stack share the stacking: each stacked frame is built once
  and both sinks encode it.
- **Sinks reading the same stage stay a few frames apart.** A sink that gets
  ahead waits for the others, so a frame one sink has built is still held
  when the next one reads it. Each sink starts fewer decode workers than it
  would alone, so together they use about the same number of threads as one
  sink.
- **Sinks with no stage in common run one after another.**
- **A sink that fails stops on its own.** It does not hold up the others,
  which finish their output. The run still exits with code 1.

Progress lines start with the sink's node id (`[26]`), and each sink's
progress is reported separately.

### Progress Output

During processing, you'll see progress updates like:

```
[2026-02-08 10:15:23.456] [cli] [info] Loading project: my-project.orcprj
[2026-02-08 10:15:23.789] [cli] [info] Project loaded: My Video Project
[2026-02-08 10:15:24.012] [cli] [info] [Progress: 0%] Starting decoding...
[2026-02-08 10:15:45.234] [cli] [info] [Progress: 5%] Processing frames...
[2026-02-08 10:16:12.567] [cli] [info] [Progress: 10%] Processing frames...
...
[2026-02-08 10:25:34.890] [cli] [info] [Progress: 100%] Decode complete
```

## Plugin management

`orc-cli plugins` edits the same registry file the GUI's **Plugin Manager**
edits,
and uses the same words for the same things. Changes take effect at the next
application launch, never mid-run. [Using Plugins](../plugins.md) walks
through installing, updating and troubleshooting plugins.

### Selectors

Every identifier `plugins list` prints is accepted verbatim by the commands
that take one, so a line of listing output is usable as input without editing.
A **selector** is the entry's plugin id when it has one, and otherwise a
`path:<path>` or `url:<asset-url>` handle; bare paths and asset URLs are
accepted too. An entry with no identity at all (a hand-edited registry can
hold one) is addressed by its position as `index:<n>`. A selector that matches
more than one entry is an error listing the candidates, never a guess; where
two candidates would print the same selector, the list offers their
`index:<n>` forms instead.

### Installed plugins

```bash
orc-cli plugins list                    # plugins you installed
orc-cli plugins list --core             # ...and the ones that ship with Orc
orc-cli plugins list --check-updates    # ...with each entry's update status
```

**Core plugins are hidden by default**, matching the Plugin Manager's unticked
**Show core plugins**; `--core` (or `--all`) includes them. Each entry reports
its `selector`, `source` and a single `status` — `Enabled` when it will load at
the next launch, otherwise the one reason it will not (`Disabled`,
`Not trusted yet`, `Needs a rebuild` — with the Orc ABI number it needs a
rebuild for — `Binary missing`, `Core plugin`).

`plugins list` never goes to the network unless `--check-updates` is passed.

### Trust

Plugins execute code locally, so **adding, installing, updating and enabling a
plugin ask for confirmation before the binary is allowed to run** — the same
warning the GUI shows. Pass `--yes` to confirm without prompting. When stdin is
not a terminal and `--yes` is absent, the command fails immediately naming
`--yes` rather than waiting for an answer that cannot arrive.

```bash
orc-cli plugins add /path/to/plugin.so --yes
orc-cli plugins add /path/to/plugin.so --id com.example.myplugin \
    --version 1.2.0 --license MIT --yes
orc-cli plugins add --url https://github.com/owner/repo/releases --yes
orc-cli plugins enable com.example.myplugin --yes
orc-cli plugins remove --dry-run com.example.myplugin   # resolve, write nothing
```

`--id`, `--version` and `--license` (an SPDX identifier) record metadata for a
local plugin file. They are refused with `--url`, because a remote plugin's
metadata comes from its release manifest. `enable` asks for confirmation only
when the entry is not trusted yet.

Withdrawing a permission grants nothing, so the commands that only take
capability away never prompt (each still accepts `--yes`, so a script can
pass the flag uniformly):

```bash
orc-cli plugins disable com.example.myplugin
orc-cli plugins untrust com.example.myplugin
orc-cli plugins remove com.example.myplugin
```

`plugins trust` and `plugins untrust` remain as explicit primitives for
scripts. `trust` is what `enable` does implicitly, so it asks the same
question; the GUI has no separate trust control, because there adding,
installing and ticking **Enabled** are the trust-granting actions.

### Available plugins

```bash
orc-cli plugins search                       # the whole curated index
orc-cli plugins search chroma --compatible   # ...matching, with a build for this host
orc-cli plugins search --installed           # ...already installed
orc-cli plugins search --available           # ...not installed yet
orc-cli plugins info org.example.plugin
orc-cli plugins install org.example.plugin --yes
```

A search term matches, ignoring case, any part of an entry's id, display
name, description or tags. `--installed` and `--available` select opposite
sets, so only one may be given. Entries are annotated `installed`,
`incompatible` or `unreachable`, exactly as
the GUI's **Browse Plugins…** dialog labels them. The id printed for an entry
is what `info` and `install` take, and for an installed entry it is also its
registry selector.

### Inspecting one plugin

```bash
orc-cli plugins info com.example.myplugin        # installed, indexed, or both
orc-cli plugins info path:/plugins/example.so    # an entry with no plugin id
```

`plugins info` accepts any selector `plugins list` prints and any id
`plugins search` prints: it describes the installed copy, the index entry, or
both when a plugin is both offered and installed. The fields it prints — and
their order — are what the Plugin Manager's **Details** pane and the **Browse
Plugins…** details pane show, so the two front ends describe a plugin
identically; for an installed copy the `installed` field says which version you
have and whether a newer release is published. An id found in neither place
fails with a message naming both places searched. A `path:` or `url:` selector
is registry-only, so it never goes to the network.

### Diagnostics

```bash
orc-cli plugins doctor
```

Reports the registry path, the runtime plugin search paths, and every
diagnostic the plugin runtime recorded while loading — the same lines the
Plugin Manager's **Diagnostics** section shows, prefixed `Info`, `Warning` or
`Error`. It reports rather than judges: finding problems is the answer to the
question, so it still exits `0`.

### Updating

```bash
orc-cli plugins updates                      # check every registered plugin
orc-cli plugins update com.example.myplugin --yes
orc-cli plugins update --all --yes           # every plugin with an update
```

An update downloads a fresh binary, so it is confirmed like an install;
`--all` confirms once for the whole batch and lists what it will update first.

## Stage introspection

`orc-cli stages` answers, without opening the GUI, what a stage is called, what
it takes and what it does — the same information the GUI's Add Stage menu,
parameter dialog and **Help...** dialog show, from the same source.

A **stage name** is the internal token — `tbc_source`, not "TBC Source". It is
what `stages info` and `stages help` accept, and what a project file's
`stage:` key holds; the display name is reported as a separate field and is
never accepted where a name belongs.

### Listing stages

```bash
orc-cli stages list --core                 # every stage this build can run
orc-cli stages list --kind source --core   # just the source stages
orc-cli stages list --plugin com.example.myplugin
orc-cli stages list --format PAL --core    # only stages usable with PAL
```

**Core stages are hidden by default**, matching `plugins list` and the Plugin
Manager's unticked **Show core plugins**; `--core` (or `--all`) includes them,
and a note reports how many were hidden. `--kind` takes `source`,
`transform`, `analysis` or `sink` — the categories the GUI's Add Stage menu
groups by. `sink` lists every output stage, analysis sinks included;
`analysis` narrows to those alone. The plugin id each entry reports is a plugin selector, so
it feeds `plugins info` and `stages list --plugin` unchanged. `--plugin` also
accepts any other selector of a registered plugin; one that names no plugin
owning a stage exits with code `2`. `--format` takes `NTSC`, `PAL`, `PAL-M` or
`SECAM` (any case), and keeps the stages that run on any system plus those
made for that one. A SECAM project does not offer the PAL-only stages, because
they work on PAL colour.

### Describing one stage

```bash
orc-cli stages info tbc_source
orc-cli stages info video_sink --format NTSC
```

Reports the stage's identity, then every parameter with its display name,
description, type, whether it is required, its default, any minimum, maximum or
allowed values, what it depends on, and the file-extension hint — the same
descriptor data the GUI's parameter dialog renders. `--format` reports the
defaults that video format selects, as the GUI does for a project of that
format.

Frame and line numbers are shown 1-based, as the GUI shows them, even though a
project file stores them 0-based. `--json` reports the stored, 0-based values
instead (see [Machine-readable output](#machine-readable-output)), which is the
form to use when writing a project file by hand.

### Stage instructions

```bash
orc-cli stages help tbc_source
```

Prints the stage's `instructions.md` as Markdown — the same document the GUI's
**Help...** context-menu action renders, read at runtime from beside the plugin
binary. A stage that ships no instructions reports that and exits with code
`1`, rather than succeeding with nothing to say.

## Editing project nodes

`orc-cli nodes` reads and edits the stages of an existing project, so a script
can take a template project made in the GUI and point it at new captures
without opening the GUI. It is the command-line form of the DAG editor and the
**Edit Parameters...** dialog.

```bash
orc-cli nodes list disc.orcprj
orc-cli nodes get disc.orcprj "Disc 1"
orc-cli nodes set disc.orcprj "Disc 1" input_path=/captures/disc1.tbc
orc-cli nodes reset disc.orcprj "Video Parameters"
orc-cli nodes set template.orcprj 1 input_path=disc2.tbc --output disc2.orcprj
```

### Naming a stage

A `<node>` is either the stage's id or its name, the label shown on the stage in
the GUI. An argument made only of digits is an id; anything else is a name,
matched exactly (case and spaces included). Names are unique within a project
and never made only of digits, so either form names exactly one stage. Give
your template's stages names you can script against, such as "Disc 1" or
"Disc 1 map", with **Rename Stage...** in the GUI.

A name or id that matches no stage exits with code `2` and lists the
project's stages with their ids and names.

### Listing stages

`nodes list` shows each stage's id, name, stage type and configuration status,
and the stage tools that apply to it. The status is the colour of the dot the
GUI draws on the stage: `green` (configured), `yellow` (partly configured) or
`red` (not configured).

For a CVBS source (`PAL_CVBS_Source`, `NTSC_CVBS_Source`, `PAL_M_CVBS_Source`,
`SECAM_CVBS_Source`) it also reports the capture's signal state and `sequence_continuous`, read
from the `.meta` file beside the configured capture. `sequence_continuous`
false means the capture has at least one discontinuity, usually a player skip,
and needs the Disc Mapper. Both are `unknown` (`null` in JSON) when no capture
is configured or its `.meta` cannot be read.

### Showing a stage's parameters

`nodes get` shows every parameter the stage takes, with the value the project
stores, or the stage's default marked `(default)` when the project stores
none. Values are the stored form, as written in the project file: frame and
line numbers are 0-based here, unlike the GUI's parameter dialog and
`stages info`, which show them 1-based.

### Setting parameters

`nodes set` takes one or more `key=value` assignments. Only the first `=`
separates the key, so a value may contain `=`. Each value is checked before
anything is saved:

- **Unknown keys are refused** (exit code `2`). The valid keys are the ones the
  stage offers in this project. A source in a Y/C project, for instance, takes
  `y_path` and `c_path` but not `input_path`, and the message says so.
- **Values are converted to the parameter's type**: a whole number for an
  integer, a number for a decimal, and `true`/`false` (or `yes`/`no`, `on`/`off`,
  `1`/`0`) for a switch. A value that does not convert is refused (exit `1`).
- **Values are checked against the parameter's range and allowed values**, the
  same limits the GUI's parameter dialog applies (exit `1`).
- **The project checks the result.** A change the project refuses, such as a
  source whose capture does not match the other sources, is reported with exit
  code `5`.

If any assignment is refused, nothing is changed. Otherwise the new values are
merged into the stage's existing ones and the project is saved: over the
project file by default, or to the file named by `--output`, leaving the
original untouched.

Strings and paths are stored exactly as typed. A relative path or a
`${PROJECT_ROOT}` path is resolved against the directory of the saved project
file when the project runs, so it keeps working when the project file and its
captures move together. When you save with `--output` to another directory,
use absolute paths or make sure the relative ones still lead to the captures.

`nodes list` and `nodes get` never modify the project file. `nodes set` and
`nodes reset` save the whole project, so they also write the renamed labels if
an older project had duplicate stage names (see [Project Files](#project-files)).

`nodes set` and `nodes reset` do not process the project; chain a
`--process` run after them:

```bash
orc-cli nodes set disc.orcprj "Disc 1" input_path=/captures/disc1.tbc \
  && orc-cli disc.orcprj --process
```

### Resetting a stage's parameters

`nodes reset` does what the **Reset** button in the stage's parameter dialog
does, then saves the project (over the project file, or to the file named by
`--output`):

```bash
orc-cli nodes reset disc.orcprj "Video Parameters"
```

- **Most stages** reset to their defaults. Every parameter that has a default
  takes it, file paths included, so resetting a source clears its capture
  path. A parameter with no default keeps its value.
- **Video Parameters** resets to the values arriving at its input: the active
  area and the white and black levels the capture reports, after any stage
  upstream of it. This is the GUI's **Reset to Metadata Values**. A template
  that points the source at each capture in turn can run `nodes reset` after
  `nodes set` so these values follow each capture. If the input cannot be read
  (no capture configured, or a missing file), the reset is refused with exit
  code `5` and nothing is saved; there are no source values to reset to. Use
  `nodes set` to give the values yourself.

```bash
orc-cli nodes set disc.orcprj "Disc 1" input_path=/captures/disc1.cvbs \
  && orc-cli nodes reset disc.orcprj "Video Parameters"
```

## Running stage tools

`orc-cli tools` runs the stage tools from the GUI's **Stage Tools** menu
against a project's stages. The ones that matter for scripting work out
parameter values from the captures themselves: the Disc Mapper writes a Frame
Map's frame list, and Source Alignment writes the alignment of the discs in a
stack. Without them a script would need the GUI for every new set of captures.

```bash
orc-cli tools list disc.orcprj
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map"
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map" --apply
```

Stages are named as for `nodes` (see [Naming a stage](#naming-a-stage)).

### Listing tools

`tools list <project>` shows, for every stage that has tools, each tool's id,
name and kind, whether it runs from the command line, and the parameters it
takes with their types and defaults. `tools list <project> <node>` shows one
stage.

| Tool id | Stage | What it does | From the CLI |
|---|---|---|---|
| `field_mapping` | Frame Map | Disc Mapper: builds the frame list from the picture numbers or CLV time codes, padding player skips | `--apply` writes `ranges` |
| `frame_map_range` | Frame Map | Frame Map Range Finder: the frames between `startAddress` and `endAddress` | `--apply` writes `ranges` |
| `source_alignment` | Source Align | Aligns the discs of a stack by picture number or CLV time code | `--apply` writes `alignmentMap` and `alignmentMode` |
| `fm_beat_calibration` | FM Beat Cancel | FM Beat Calibration: measures the master's FM carrier from the beat on the stage's input | `--apply` writes `carrier_black_mhz` |
| `edge_ring_calibration` | Edge Ring Correct | Edge Ring Calibration: fits the ring and halo templates window by window and keeps only windows certified better on held-out frames | `--apply` writes `ring_track` |
| `channel_calibration` | Channel Equalise | Channel Calibration: measures the edge smear from the VITS on field 1 line 19 | `--apply` writes `smear_fraction` and `smear_tau_samples` |
| `picture_calibration` | Video Sink | Picture Calibration: finds the colour bars on the disc and measures them, then checks the correction by decoding them again. No parameters | `--apply` writes `contrast`, `brightness`, `chroma_gain` and, on NTSC, `chroma_phase` |
| `channel_tracking` | Channel Equalise | Channel Tracking: follows the edge smear along the source from line 19 of every field and the picture's edges, certified never worse than Channel Calibration's | `--apply` writes `smear_track` and `smear_track_field2` |
| `dropout_analysis`, `snr_analysis`, `burst_level_analysis` | The analysis sinks | Run the sink and report its per-frame results | Report only; `--csv` writes them |
| `mask_line_config`, `ffmpeg_preset_config` | Mask Line, video sinks | Preset pickers | No: set the parameters with `nodes set` |
| `dropout_editor` | Dropout Map | Marking dropouts by hand | No: GUI only |
| `teletext_analysis`, `nabts_analysis` | Teletext and NABTS sinks (teletext plugin) | Browse the decoded pages and records | No: the sinks write their files with `--process` |

The interactive tools stay in the GUI because they need a person looking at
the picture or choosing from a browser. `tools run` refuses them (exit `1`)
and names what to use instead.

### Running a tool

`tools run <project> <tool> --node <node>` runs the tool and reports what it
found: its summary, its statistics and, for a tool that writes parameters, the
values it would set. On its own this is a **dry run** and the project file is
not touched:

```bash
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map"
```

`--apply` writes those values to the stage and saves the project, over the
project file or to the file named by `--output`:

```bash
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map" --apply
orc-cli tools run disc.orcprj source_alignment --node Align --apply \
  --output aligned.orcprj
```

The values are merged into the stage's other parameters, so a Frame Map keeps
its padding settings when the Disc Mapper writes its frame list.

`--param key=value` sets one of the tool's own parameters (repeat it for
more), checked the same way as `nodes set` (exit `2` for a key the tool does
not take, exit `1` for a value that does not fit). Parameters you leave out
start from the defaults the GUI's tool dialog shows:

```bash
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map" \
  --param include_lead_in_out=false --apply
orc-cli tools run disc.orcprj frame_map_range --node "Disc 1 map" \
  --param startAddress=1000 --param endAddress=2000 --apply
orc-cli tools run stack.orcprj source_alignment --node Align \
  --param alignmentMode=first_common_frame --apply
```

A tool that should produce values and produces none, such as the Disc Mapper
on a capture with no readable picture numbers, counts as failed (exit `6`), so
a disc that cannot be mapped is never stacked silently.

Map each disc before aligning the stack: Source Alignment reads the discs
through their Frame Maps. [Refreshing a project](#refreshing-a-project) runs
them in that order for you.

### Checks before a tool runs

Before any analysis starts, `tools run` refuses (exit `5`) when:

- a source the stage reads from is not configured;
- the stage reads from both `.tbc` and `.cvbs` captures. A stack takes all its
  discs from `tbc_source` or all from the CVBS sources, never a mix, and the
  message names the sources of each kind.

### Analysis sinks

The Dropout, SNR and Burst Level analysis sinks have one tool each. Running it
processes the sink's input, the same work as **Trigger Stage** on the sink, and
reports a summary (frames analysed, and the mean, minimum and maximum of each
measure) plus every frame's figures in `--json`. `--csv <file>` also writes
the per-frame results as CSV, in the sink's own format, without changing the
sink's saved settings:

```bash
orc-cli tools run stack.orcprj snr_analysis --node "SNR Analysis Sink" \
  --json --csv stack-snr.csv
```

A script can use these to drop a poor capture before stacking, for example a
disc whose mean white SNR is well below the others'.

To run several analysis sinks on one read of the capture, repeat `--node` and
list each sink's tool, separated by commas. Each node runs the listed tool it
offers. The sinks run side by side and share the capture's reads, so the
capture is read once rather than once per measure:

```bash
orc-cli tools run disc.orcprj snr_analysis,burst_level_analysis,dropout_analysis \
  --node "SNR Analysis Sink" --node "Burst Level Analysis Sink" \
  --node "Dropout Analysis Sink" --json
```

Give `--csv` once per `--node`, in the same order, or not at all. Several
nodes take no `--param` or `--apply`. The report has one `nodes` entry per
sink, in the order given. The exit code is `130` if the run was cancelled,
otherwise `6` if any sink failed.

### Progress and cancelling

Progress lines go to stderr, at most one every few per cent. `--quiet` turns
them off and limits the log to warnings and errors. Ctrl-C asks the tool to
stop and exits with code `130`; while the stages before the tool are still
being prepared the request waits, and a second Ctrl-C stops at once.

## Refreshing a project

A template can record which tool works out each stage's values, so one
command re-runs them all on new captures:

```bash
orc-cli tools refresh stack.orcprj
orc-cli tools refresh stack.orcprj --json --process > stack.report.json
```

For a stack this maps every disc and then aligns them, in the right order, and
saves the project once at the end. See
[Stacking multiple discs](multi-disc-stacking.md) for the whole workflow.

### Choosing a stage's refresh tool

Each stage can have one refresh tool, stored in the project with the tool
parameters to run it with. Only a tool that writes its result to the stage
can be one: the Disc Mapper, the Frame Map Range Finder and the Frame
Corruption Generator on a Frame Map, and Source Alignment on a Source Align.

In the GUI, open the tool from the stage's **Stage Tools** menu, set its
parameters, tick **Use this tool when refreshing from the CLI**, and press
**Apply to Stage** or **OK**. Save the project to keep the choice.

From the command line, use `tools refresh-config`:

```bash
orc-cli tools refresh-config stack.orcprj "Disc 1 map" field_mapping
orc-cli tools refresh-config stack.orcprj "Disc 2 map" field_mapping \
  --param include_lead_in_out=false
orc-cli tools refresh-config stack.orcprj Align source_alignment
orc-cli tools refresh-config stack.orcprj "Disc 2 map" --clear
```

`--param` is checked as for `tools run`; parameters you leave out take the
tool's defaults when the refresh runs. A tool the stage does not offer exits
with code `2`; a tool that writes nothing to the stage, such as an analysis
sink's, exits with `1`. The project is saved, over the project file or to the
file named by `--output`. `nodes list` and `nodes get` show each stage's
refresh tool ("Refreshed by").

### What a refresh does

`tools refresh <project>`:

1. **Checks everything first.** Each refresh tool must still be one the stage
   offers, its stored parameters must still exist, and the stage must pass the
   [checks before a tool runs](#checks-before-a-tool-runs). A problem stops
   the refresh before any tool runs, with the same exit codes as `tools run`.
2. **Runs the tools in pipeline order.** A stage runs after every stage it
   reads from, so each Frame Map is mapped before the Source Align that reads
   the discs through it. Stages the order leaves free run lowest id first.
   The Disc Mapper runs on two discs at a time. The two share the four
   readers that one disc's mapping uses, so while one disc works out its
   mapping the next disc is already being read. Progress is still shown one
   disc at a time, in this order.
3. **Applies each result, in this order, before any tool that reads it
   runs**, so Source Alignment sees the frame lists the Disc Mapper has just
   worked out.
4. **Stops at the first tool that fails**, produces no values (exit `6`), has
   its result refused (exit `5`) or is cancelled (exit `130`). The tools after
   it do not run; a Disc Mapper already running alongside it is stopped.
5. **Saves once, at the end, only if every tool succeeded**, over the project
   file or to `--output`. A refresh never leaves a half-refreshed project: the
   file is either fully refreshed or unchanged.

A refresh always runs every refresh tool, even when the captures have not
changed since the last one.

Options:

- `--only <tool>[,<tool>...]` runs only the stages refreshed by those tools,
  in the same order. A tool no stage uses exits with code `2`.
- `--dry-run` runs every tool and applies each result in memory, so later
  tools see it, but saves nothing. It cannot be combined with `--output` or
  `--process`.
- `--process` processes the saved project afterwards, exactly as
  `orc-cli <project> --process` does. It runs only when the refresh saved; a
  processing failure exits with code `1`.
- `--json` writes the report described under
  [Machine-readable output](#machine-readable-output); `--quiet` turns off
  the progress lines.

Progress lines name the step (`[2/3] field_mapping on 'Disc 2 map'`).
Ctrl-C works as for `tools run`, and leaves the project unchanged.

## Preview images and A/B comparisons

`orc-cli preview` writes what the GUI's preview window shows, without the GUI:
one stage's picture as a PNG, or two stages' pictures as a lossless animated
WebP that flickers between them. Flicking between two versions of the same
picture shows differences of a few percent that two still images placed side
by side hide.

```bash
orc-cli preview outputs disc.orcprj --node "Video Sink"
orc-cli preview render disc.orcprj --node "Video Sink" --frame 120 --scale 2 -o f120.png
orc-cli preview compare disc.orcprj --a "Video Sink" --b "Video Sink 2" --frame 120 \
    --crop auto --scale 2 -o ab.webp
```

Stages are named as for `nodes` (see [Naming a stage](#naming-a-stage)).
**Frame numbers start at 1**, as the preview window shows them.

In orc-gui the same comparison is the preview window's **View → Compare
with...** window (see [A/B Compare](../gui-user-guide/dialogues/preview.md#ab-compare)),
which shows the `preview compare` command for what it is showing.

### Listing a stage's outputs

`preview outputs <project> --node <node>` lists each output the stage's
preview offers: its type, its option id, the name the preview window's mode
selector shows, how many frames it has, and the size of its first frame in
samples. `--json` writes the same as an object with `node` and an `outputs`
array; see [Machine-readable output](#machine-readable-output).

```text
Preview outputs of 'Video Sink' (id 4) (2):
  Type   Option                            Name        Frames  Size
  frame  phase2_colour_carrier             Interlaced  1       1135 x 625
  frame  phase2_colour_carrier_sequential  Sequential  1       1135 x 625
```

The type and option id are what `render` and `compare` take as
`--output-type` and `--option`. Different kinds of stage offer different
options: a source's frames are `interlaced_clamped` and the like, a Video
Sink's are its decoded colour.

### Writing one picture

`preview render <project> --node <node> --frame <N> -o <file.png>` writes one
frame of a stage's preview as a PNG.

| Option | Default | |
|---|---|---|
| `--output-type TYPE` | `frame` | `field1`, `field2`, `frame`, `frame-reversed`, `split`, `luma`, `chroma` or `composite` |
| `--option ID` | The first output of that type | An option id, as `outputs` lists it |
| `--scale K` | `1` | Enlarge K times, 1 to 8, each sample becoming a K × K block (no smoothing) |
| `-o FILE`, `--output FILE` | Required | The file to write |

### Comparing two stages

`preview compare <project> --a <node> --b <node> --frame <N> -o <file.webp>`
renders the same frame of both stages and writes a two-frame animation, A then
B, each labelled, that loops forever. With the default stretch each frame is
the picture with a contrast-stretched copy beside it: the copy shows the
picture's difference from the local median of A, multiplied, so small changes
in level and detail stand out when it flickers.

`--output-type`, `--option` and `--scale` work as for `render`; the option
defaults to A's first output of that type, and B must offer the same one.

| Option | Default | |
|---|---|---|
| `--crop x,y,w,h` | The whole picture | Cut both pictures to this rectangle, in native samples |
| `--crop auto` | | Cut both pictures to the window where A and B differ most |
| `--crop-size w,h` | `320,240` | The window size for `--crop auto` |
| `--stretch GAIN` | `4` | The stretched copy's gain; `0` leaves the copy out |
| `--stretch-window N` | `15` | Odd width and height, in samples, of the median window the stretch uses |
| `--interval MS` | `800` | How long each of A and B is shown, 1 to 60000 |
| `--diff-output FILE` | Not written | Also write B − A about mid grey, multiplied by 4, as a PNG at the same crop and scale |

Every option is checked before anything is rendered. The command then prints
what it wrote, with the crop it used:

```text
Wrote ab.webp: A 'Video Sink' (id 4), B 'Video Sink 2' (id 5), frame 120, --output-type frame --option phase2_colour_carrier
  Frames: 2 of 1288 x 480, 800 ms each, looping forever
  Crop:   412,96,320,240
```

The crop is printed as `x,y,w,h`, so passing it back with `--crop` repeats an
auto crop exactly. When A and B are identical inside the crop, a note says so:
the file still flickers, but only its A and B labels change.

The pictures stay on the native sample grid. Neither 4:3 aspect correction nor
any smoothing is applied, since either would blur single-sample differences,
and dropout highlighting is never drawn. The WebP is lossless, so it can be
attached to an issue or pull request as it is to show what a change does.

#### Frame N is each stage's own

Each stage's frame N is its own frame N. A stage that renumbers frames (Frame
Map, Source Align, Source Join) on only one of the two paths can make the two
show different pictures. When the two stages have different frame counts,
`compare` warns about it on stderr and still writes the file.

#### Example: comparing decoder settings

To see what a decoder setting does, branch a second Video Sink from the same
input, give it the other setting, and compare the two. In orc-gui, add the
second sink and connect it to the same stage as the first; from a script,
start from a project that already has both:

```bash
orc-cli nodes set disc.orcprj "Video Sink 2" decoder_type=ntsc3d
orc-cli preview compare disc.orcprj --a "Video Sink" --b "Video Sink 2" \
    --frame 1200 --crop auto --scale 3 --diff-output diff.png -o decoders.webp
```

Both sinks read the same input, so only the decoder differs between the
frames.

## Machine-readable output

Every query command takes `--json`:

```bash
orc-cli plugins list --json
orc-cli plugins search --json
orc-cli plugins info com.example.myplugin --json
orc-cli plugins updates --json
orc-cli plugins doctor --json
orc-cli stages list --core --json
orc-cli stages info tbc_source --json
orc-cli nodes list disc.orcprj --json
orc-cli nodes get disc.orcprj "Disc 1" --json
orc-cli tools list disc.orcprj --json
orc-cli tools run disc.orcprj field_mapping --node "Disc 1 map" --json
orc-cli tools refresh stack.orcprj --json
orc-cli preview outputs disc.orcprj --node "Video Sink" --json
```

`plugins list`, `plugins search`, `plugins info`, `plugins doctor`,
`stages info`, `nodes get`, `tools run`, `tools refresh` and
`preview outputs` emit one object;
`plugins updates`, `stages list`, `nodes list` and `tools list` emit an array.
Keys are the
presenter's own field names — lower case with underscores, never a display
label — and a field with nothing to say is still there, as `""`, `[]` or
`null`, so every entry has the same shape.

```bash
# Enable everything that is registered but not trusted yet
orc-cli plugins list --json \
  | python3 -c 'import json,sys
for e in json.load(sys.stdin)["entries"]:
    if e["load_state"] == "not_trusted": print(e["selector"])' \
  | xargs -rn1 orc-cli plugins enable --yes
```

Points to script against:

- **Identifiers come back verbatim.** Every plugin object carries `selector`
  and every stage object carries `name`; pass either straight back to the
  commands that take one. No string surgery on the other fields.
- **States are stable ids, not the words the table prints.** `load_state` is
  `will_load` / `disabled` / `not_trusted` / `abi_mismatch` / `file_missing` /
  `core`; an update `status` is `up_to_date` / `update_available` /
  `unreachable` / `unknown` / `not_applicable`; a diagnostic `severity` is
  `info` / `warning` / `error`; a stage `kind` is `source` / `transform` /
  `analysis` / `sink`, each a word `--kind` accepts. The labels stay in the
  human output, where they can be reworded.
- **Booleans and numbers are JSON booleans and numbers**, not the `yes`/`no`
  the table prints.
- **Parameter defaults are the stored, 0-based values**, rather than the
  1-based frame and line numbers `stages info` displays — this side is read by
  a machine, so it carries what a project file stores.
- **Only the document is on stdout.** Runtime log lines go to stderr in this
  mode, so `--json` output can be piped straight into a parser.
- **The plugin documents.** `plugins list` carries `registry_path`, `entries`
  (one registry entry each: `selector`, `plugin_id`, `plugin_version`, `path`,
  `enabled`, `trust_state`, `license_spdx`, `is_core_plugin`,
  `required_host_abi`, `host_abi_version`, `abi_compatible`, `is_loaded`,
  `path_exists`, `load_state`, `load_state_detail`, the release and source
  fields, and `update`, which is `null` without `--check-updates`) and
  `loaded_plugins` (`selector`, `plugin_id`, `plugin_version`, `path`,
  `license_spdx`, `is_core_plugin`, `registered_stage_names`).
  `plugins search` carries the index state (`schema_version`, `available`,
  `from_cache`, `offline`, `host_abi_version`, `source_url`, `error_message`)
  and `entries` (`selector`, `id`, `display_name`, `description`, `version`,
  `latest_tag`, `maintainer`, `license_spdx`, `source_repo_url`, `tags`,
  `has_compatible_build`, `release_unreachable`, `already_installed`,
  `compatibility_message`). `plugins info` carries `selector`, `installed` (a
  registry entry) and `indexed` (an index entry), either `null` where the
  plugin is not known. An update status (`plugins updates`, and a registry
  entry's `update`) carries `selector`, `plugin_id`, `installed_version`,
  `latest_version`, `latest_tag`, `status` and `message`. `plugins doctor`
  carries `registry_path`, `search_paths` and `diagnostics` (`severity`,
  `path`, `message`).
- **A stage object** (`stages list`, and the top of `stages info`) carries
  `name`, `display_name`, `description`, `kind`, `is_source`, `is_sink`,
  `is_core_plugin` and `owning_plugin_id`. `stages info` adds `parameters`,
  each with `name`, `display_name`, `description`, `type`,
  `file_extension_hint`, `output_path`, and `constraints`: `min_value`,
  `max_value`, `default_value`, `allowed_strings` (objects of `value`, the
  stored form, and `label`), `required`, and `depends_on` (`parameter_name`,
  `required_values`, `hide_when_disabled`, or `null`).
- **A project node object** carries `id`, `label`, `stage` and `status`
  (`green` / `yellow` / `red`); pass `id` or `label` back as a `<node>`.
  `nodes list` and `nodes get` add `tool_refresh`: the stage's refresh tool as
  `tool` and `parameters` (the stored values, typed), or `null` when it has
  none. `nodes list` adds `tools`, the ids of the stage tools that apply, and
  for a CVBS source `signal_state` and `sequence_continuous` (`null` when
  unknown).
  `nodes get` adds `parameters`, one object per parameter with `name`, `type`,
  `value` (typed as declared, the stored 0-based form), `set` (false when the
  value is the stage's default) and `declared` (false for a stored value the
  stage no longer takes).
- **A `tools list` entry** is a stage (`id`, `label`, `stage`) with `tools`:
  per tool `id`, `name`, `kind` (`analysis`, `batch_analysis`,
  `config_dialog`, `non_modal_editor`, `preview_utility` or
  `plugin_view`), `runnable`, `not_runnable_reason` when it is not,
  `can_apply`, and `parameters` (`name`, `type`, `default`, `allowed`,
  `description`).
- **A `tools run` report** is written whenever the tool ran, including when it
  failed or was cancelled; a refusal before the run prints only the error.

  ```json
  {
    "project": "disc.orcprj",
    "nodes": [
      {
        "id": 4, "node": "Disc 1 map", "stage": "frame_map",
        "tool": "field_mapping",
        "status": "success",
        "summary": "…",
        "statistics": { "paddingFrames": 12, "…": 0 },
        "items": [],
        "parameter_changes": { "ranges": "0-12345" },
        "sources": [
          { "id": 1, "label": "Disc 1", "stage": "NTSC_CVBS_Source",
            "signal_state": "STANDARD_STABLE_LOCKED",
            "sequence_continuous": false }
        ]
      }
    ],
    "applied": false,
    "saved": false,
    "saved_to": null
  }
  ```

  `status` is `success`, `failed` or `cancelled`. `parameter_changes` holds
  the values `--apply` writes (or wrote), and is `null` for a tool that writes
  none. `items` lists the tool's findings (`type`, `message`, `start_frame`,
  `end_frame`). An item that carries figures a script needs adds a `data`
  object of them, in the same types as `statistics`; an item without figures
  has no `data` key. Source Alignment Analysis writes one `info` item per
  input with its capture comparison figures (see
  [Multi-disc stacking](multi-disc-stacking.md#reading-the-capture-comparison-from-a-script)).
  `sources` lists the `.tbc` and `.cvbs` sources the stage reads from; a CVBS
  source adds `signal_state` and `sequence_continuous` (`null` when unknown).
  `nodes` has one entry per analysis sink when several run on one read
  (`--node` repeated), and one entry otherwise. An analysis sink's report adds `results`: `kind` (`dropout`,
  `snr` or `burst_level`), `total_frames`, and `frames`, one object per frame
  with `frame` (1-based) and that sink's figures (`dropout_count` and
  `dropout_length_samples`; `white_snr` and `black_psnr`; or
  `median_burst_10bit`), `null` where a frame has no reading.
- **A `tools refresh` report** has one `nodes` entry per refreshed stage, in
  the order the tools ran, each in the `tools run` shape. A stage after a
  failure has `status` `skipped`. Instead of `applied` it carries:

  ```json
  {
    "project": "stack.orcprj",
    "dry_run": false,
    "nodes": [ { "node": "Disc 1 map", "tool": "field_mapping", "…": "…" } ],
    "completed": true,
    "saved": true,
    "saved_to": "stack.orcprj",
    "processed": null
  }
  ```

  `completed` is true when every tool succeeded. `processed` is `true` or
  `false` after `--process`, and `null` without it or when nothing was saved.
  Like the `tools run` report, it is written whenever a tool ran; a refusal
  before the first tool prints only the error.

## Exit Codes

- `0`: Success - all operations completed successfully
- `1`: Error - processing failed or invalid arguments

The `plugins`, `stages`, `nodes`, `tools` and `preview` subcommands add more
specific codes so a script can tell the cases apart:

- `2`: Not found - no plugin matched the selector, or it matched more than one;
  or no stage of that name is registered (near matches are listed); or no
  stage in the project has that id or name; or `nodes set`,
  `tools run --param` or `tools refresh-config --param` named a parameter the
  stage or tool does not take; or the stage does not offer that tool (its tools are
  listed); or a stage's refresh tool, or one of its stored parameters, no
  longer exists; or `tools refresh --only` named a tool no stage is refreshed
  by
- `3`: Unavailable - the curated index or a release could not be reached
  (including `plugins info` for an id that is not installed when the index
  cannot be read)
- `4`: Trust declined - confirmation was required and not given; nothing was
  recorded
- `5`: Project rejected - the project refused a `nodes set` or `nodes reset`
  change or a tool's result, for example a source that does not match the
  project's other sources; or `nodes reset` could not read the video
  parameters arriving at a Video Parameters stage; or `tools run` or
  `tools refresh` found a source not configured, or `.tbc` and `.cvbs`
  sources mixed in one stack. Nothing was saved
- `6`: Analysis failed - the tool ran but failed, or produced none of the
  values it should; nothing was saved
- `130`: Cancelled - interrupted with Ctrl-C; nothing was saved

For `nodes` and `tools`, `1` covers a project that cannot be loaded or saved,
a value that does not fit its parameter's type, range or allowed values, and
for `tools run` an interactive tool, `--apply` on a tool with nothing to apply,
and options that do not go together (`--output` without `--apply`, `--csv`
with a tool that is not an analysis sink's). For `tools refresh-config` it
covers a tool that writes nothing to the stage; for `tools refresh`, a project
with no refresh tools, `--dry-run` with `--output` or `--process`, and a
`--process` run that fails. `3` and `4` never come from `nodes` or `tools`.

For `preview`, `2` is a stage the project does not have, and `5` a project
whose graph cannot be built. `1` covers a project that cannot be loaded, any
option that is not valid, a frame beyond either stage's last, an output or
option a stage does not offer (what it does offer is listed), a crop outside
the picture, a failed render, and a file that cannot be written.

Always check the exit code in scripts:

```bash
if orc-cli project.orcprj --process; then
    echo "Processing successful!"
else
    echo "Processing failed!" >&2
    exit 1
fi
```

## Project Files

### Project File Format

Project files (`.orcprj`) are YAML-based files that define:

- Source configurations (input TBC files)
- DAG structure (processing nodes and connections)
- Node parameters (decoder settings, output formats, etc.)
- Project metadata (name, description, video format)
- Optional `required_plugins` metadata for third-party plugin-backed stages

When a project contains stages supplied by third-party plugins, Decode-Orc now
saves a root-level `required_plugins` block in the `.orcprj` file. Each entry
records the plugin identity, repository or release URL metadata, ABI
expectation, and the stage names from that plugin that are still used by the
project.

This block is refreshed every time the project is saved:

- Plugin entries are kept only if at least one of their stage names is still present in the current DAG
- Plugin metadata is refreshed from the current local plugin registry when available
- Stale entries are removed automatically if the corresponding plugin-backed stages were deleted while editing

If a project is opened on a machine where one of those stages is unavailable,
Decode-Orc uses the saved `required_plugins` metadata to give a more specific
missing-stage error that can point the user at the expected plugin and its
repository URL.

Each node's `user_label` (the name shown on the stage in the GUI) is unique
within the project, and is never empty or made only of digits. A project whose
labels break this rule, such as one saved by an older version or edited by
hand, still loads: duplicates get an ascending number appended ("Frame Map 1",
"Frame Map 2", … in node-id order). Processing a project, `nodes list` and
`nodes get` apply this in memory and do not rewrite the file; `nodes set` and
`nodes reset` save the project and so write the new names with it. See
[Migration](../misc/migration.md#unique-stage-names).

A node may carry an optional `tool_refresh` block naming the tool
`orc-cli tools refresh` runs for it, with the tool parameters in the same
typed form as the node's own `parameters`:

```yaml
- id: 4
  stage: frame_map
  user_label: Disc 1 map
  tool_refresh:
    tool: field_mapping
    parameters:
      include_lead_in_out: { type: bool, value: false }
  parameters:
    ranges: { type: string, value: "0-4999" }
```

Set it with the GUI's **Use this tool when refreshing from the CLI** option or
`orc-cli tools refresh-config` rather than by hand (see
[Refreshing a project](#refreshing-a-project)). Projects without it are
unaffected. A version of Decode-Orc older than the refresh feature opens such
a project but drops the block when it saves it.

### Creating Projects

A project is the only way to describe a pipeline for `orc-cli`: build it, then
run it with `--process`. Project files are typically created using `orc-gui`,
but since a `.orcprj` file is plain YAML they can also be:

- Hand-edited or generated by a script. `orc-cli stages list --json` and
  `orc-cli stages info <stage> --json` describe every stage and every parameter
  it takes, with defaults in the stored, 0-based form a project file uses (see
  [Stage introspection](#stage-introspection))
- Made once as a template and pointed at new captures for each run with
  `orc-cli nodes set` (`--output` writes a copy and leaves the template
  untouched) — see [Editing project nodes](#editing-project-nodes)
- Version controlled (recommended for reproducibility)

To feed one decode into another, write the first to a file (CVBS Sink, for
example) and read that file with a source stage (CVBS Source) in the next
project.

### Project Compatibility

Projects created in the GUI can be executed in the CLI without modification. This ensures:

- Consistent results across interfaces
- Batch processing of GUI-created projects
- Easy integration into automated workflows

## Common Use Cases

### Stacking several discs

To decode several captures of one title with ld-decode, or capture them as
`.cvbs`, and stack them without opening the GUI for each batch, build one
template project in the GUI and drive it with `nodes set` and
`tools refresh`. [Stacking multiple discs](multi-disc-stacking.md) walks
through it for both capture formats, with complete scripts.

### Batch Processing Multiple Files

Process multiple projects in a loop:

```bash
for project in *.orcprj; do
    echo "Processing $project..."
    orc-cli "$project" --process --log-level info
done
```

### Automated Workflow

Integrate into a processing pipeline:

```bash
#!/bin/bash
set -e

# Process video
orc-cli capture1.orcprj --process --log-file capture1.log

# Check for errors
if [ $? -ne 0 ]; then
    echo "Processing failed, check capture1.log"
    exit 1
fi

# Continue with next step...
```

### Monitoring Progress

Capture and monitor progress in real-time:

```bash
orc-cli project.orcprj --process 2>&1 | tee -a processing.log
```

## Error Handling

### Common Errors

**Project file not found:**
```
Error: No project file specified
```
→ Ensure the `.orcprj` file path is correct

**Missing command:**
```
Error: No command specified. You must use --process
```
→ Add the `--process` flag

**Processing failure:**
```
Failed to load project: <reason>
```
→ Check project file syntax and input file paths

**Removed command-line pipeline option:**
```
Error: --source has been removed. Build a project (in orc-gui, or by editing a template
with 'nodes set') and run it with --process.
```
→ Describe the pipeline in a project file and run it with `--process`; see
[Removed command-line pipelines and stdio piping](../misc/migration.md#removed-command-line-pipelines-and-stdio-piping)
in the migration notes. The same applies to `-i`, `--filters`, `-f`,
`--sink`, `-o`, `--export-project`, `--video-format` and `--source-type`.

**Unknown stage:**
```
Error: no stage named '<name>' is registered in this build of Decode-Orc
```
→ Use a stage name that `orc-cli stages list --core` prints

### Crash Diagnostics

If `orc-cli` crashes unexpectedly, it automatically creates a diagnostic bundle containing:

- System information (OS, CPU, memory)
- Stack backtrace showing crash location
- Application logs
- Core dump file (when available)

The crash bundle is saved as a ZIP file in the current working directory, on
Linux, macOS and Windows alike:

```
crash_bundle_YYYYMMDD_HHMMSS.zip
```

When reporting issues, attach this bundle to your bug report on [GitHub Issues](https://github.com/decode-orc/decode-orc/issues).
See [Issue Reporting](../misc/issue-reporting.md) for full details of the bundle
contents and the locations used by `orc-gui`.
