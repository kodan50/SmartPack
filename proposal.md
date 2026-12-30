# Proposal: SmartPack and GenerativeWorkbench Asset Storage Integration

## 1. Overview

This proposal describes an integration between **SmartPack** and
**GenerativeWorkbench** that allows GenerativeWorkbench to manage large
collections of generative-AI assets without requiring every asset to
remain fully extracted on local storage.

The central idea is to let SmartPack handle archive storage,
compression, integrity, and extraction, while GenerativeWorkbench
handles asset discovery, usage tracking, lifecycle decisions, and the
user experience.

The projects should remain independently useful. GenerativeWorkbench
should be able to use SmartPack as an optional storage backend, while
SmartPack should remain a standalone archiving tool that does not depend
on GenerativeWorkbench.

A longer-term extension could make archived files appear in their normal
filesystem locations and restore them automatically when an application
tries to use them. A still more ambitious extension could provide file
data on demand without first extracting the entire file.

## 2. Goals

-   Reduce the local storage footprint of large model and asset
    collections.
-   Keep archived assets discoverable from GenerativeWorkbench.
-   Restore an archived asset when a user or workflow needs it.
-   Track asset usage so old or infrequently used assets can be
    suggested for archiving.
-   Preserve SmartPack's independence and archive-format utility.
-   Establish an integration boundary that other applications could use
    in the future.
-   Keep the initial implementation practical, without requiring a
    filesystem driver.

## 3. Responsibilities and boundaries

### SmartPack

SmartPack remains responsible for:

-   Creating and managing `.smpk` archives.
-   Compression and per-file storage-method selection.
-   Deduplication and archive integrity.
-   Listing archive contents and metadata.
-   Extracting individual files or selected sets of files.
-   Adding files to archives and updating archive contents.
-   Verifying archived data.
-   Providing a stable command-line interface and, where appropriate, a
    reusable library/API.

SmartPack should not make decisions about whether a particular model is
old, unused, or safe to archive. Those decisions belong to the
application or user.

### GenerativeWorkbench

GenerativeWorkbench remains responsible for:

-   Discovering and indexing generative assets.
-   Recording asset metadata and last-used information.
-   Tracking whether an asset is local, archived, remote, or missing.
-   Identifying assets that may be suitable for archival.
-   Asking for user approval or applying user-configured storage
    policies.
-   Requesting archive, restore, verification, and listing operations
    from SmartPack.
-   Ensuring an asset is available before launching a workflow that
    depends on it.

GenerativeWorkbench should not need to understand SmartPack's internal
compression implementation or manipulate archive internals itself.

### Integration boundary

The projects should communicate through a documented interface rather
than tightly coupling their internal code.

Possible interfaces include:

-   A SmartPack command-line interface with machine-readable output.
-   A reusable SmartPack library.
-   A local service/API, if later justified by concurrent access or more
    complex orchestration.

The first implementation should use the simplest reliable interface. A
CLI with structured output may be sufficient initially.

## 4. Asset availability states

GenerativeWorkbench should represent an asset's availability explicitly.

  -----------------------------------------------------------------------
  State                               Meaning
  ----------------------------------- -----------------------------------
  **Local**                           The complete asset exists at its
                                      expected local path.

  **Archived**                        The asset is stored in a known
                                      SmartPack archive and can be
                                      restored.

  **Remote**                          The asset is known to be
                                      downloadable from an external
                                      source but is not local.

  **Missing**                         No usable local, archived, or known
                                      remote copy is available.

  **Restoring**                       The asset is currently being
                                      retrieved from an archive.

  **Unavailable / Error**             The asset is known, but its archive
                                      or source cannot currently be
                                      accessed or verified.
  -----------------------------------------------------------------------

The interface should make these states understandable without requiring
users to know where or how SmartPack stores the data.

## 5. Usage-based archival workflow

GenerativeWorkbench could record when assets are used and offer archival
candidates based on configurable policies.

Potential signals include:

-   Last-used date.
-   Frequency of use.
-   Asset size and estimated storage savings.
-   Whether the asset is referenced by saved workflows or projects.
-   Whether the asset is a dependency of another asset or workflow.
-   Whether a verified archive copy already exists.

Example:

1.  GenerativeWorkbench identifies models that have not been used for a
    configurable period.
2.  It presents candidates with their sizes, last-used dates, and
    estimated space savings.
3.  The user selects assets to archive, or an explicitly configured
    policy selects them.
4.  GenerativeWorkbench asks SmartPack to add the assets to an archive.
5.  SmartPack verifies the archived entries.
6.  Only after successful verification does GenerativeWorkbench remove
    the original local copies.
7.  The asset index is updated to mark those assets as archived.

**Safety requirement:** Never delete the original local copy merely
because an archive operation returned success. The archive entry must be
verified first. Failed or interrupted operations must leave the original
intact.

Archival should initially be user-approved. Automatic policies can be
added later, with clear exclusions and safeguards.

## 6. On-demand restoration

When a user selects an archived asset, or a workflow requires one,
GenerativeWorkbench can restore it automatically.

Example:

1.  A workflow requests `DreamShaper.safetensors`.
2.  GenerativeWorkbench checks its asset index.
3.  The index reports that the asset is archived in a particular `.smpk`
    archive.
4.  GenerativeWorkbench requests extraction of that specific archive
    entry.
5.  SmartPack restores the file to its expected local path or a
    configured staging/cache location.
6.  GenerativeWorkbench verifies that the file is available and updates
    its index.
7.  The workflow continues.

The user experience could be as simple as:

> This model is archived. Restore it now?

For workflows configured for automatic restoration, this step could
happen without an additional prompt.

Restoration should handle insufficient disk space, missing archives,
failed verification, interrupted extraction, and conflicting files. It
should not silently overwrite a different local file.

## 7. SmartPack capabilities to support the integration

The following capabilities would make SmartPack a useful backend for
asset managers and other applications.

### 7.1 Archive listing and inspection

Provide a machine-readable way to:

-   List archive entries without extracting them.
-   Retrieve an entry's stored path, size, metadata, and checksum.
-   Identify the compression/storage method used.
-   Report archive-level information and integrity status.

### 7.2 Single-file extraction

Allow an application to extract one named entry from an archive without
extracting the entire archive.

This is a foundational requirement for practical integration.

The operation should support:

-   Exact entry selection.
-   A caller-specified destination.
-   Safe path handling.
-   Existing-file conflict policies.
-   Verification of extracted data.
-   Clear exit status and machine-readable errors.

### 7.3 Selective extraction

Allow extraction of multiple specified entries or a defined subset,
without extracting unrelated files.

### 7.4 Adding files and updating archives

Allow applications to add files to an archive and, where supported,
replace or update selected entries.

Updating an archive should not require the caller to manually extract
and re-create everything. SmartPack can decide how to rebuild or reuse
unaffected data internally.

The implementation should preserve archive integrity and avoid leaving a
partially updated archive if an operation fails.

### 7.5 Verification

Provide entry-level and archive-level verification.

GenerativeWorkbench should be able to confirm that an archived asset is
intact before relying on it or deleting its local copy.

### 7.6 Machine-readable interface

Provide stable, documented output suitable for application integration.
Human-readable console output should not be the only way to determine
whether an operation succeeded or to discover an archive entry's
details.

## 8. Longer-term option: virtual filesystem and on-demand hydration

A future extension could make archived files appear at their expected
filesystem paths even when their full contents are not currently stored
as ordinary local files.

This is a more ambitious feature and is not required for the initial
integration.

### 8.1 On-demand restoration (recommended first virtual-storage step)

A filesystem integration or provider identifies a file as archived. When
an application attempts to open it:

1.  The filesystem layer recognizes the archived-file placeholder or
    provider-managed entry.
2.  It asks the storage backend to restore the complete file.
3.  SmartPack extracts the file into a local cache or its expected path.
4.  The application receives an ordinary, fully available file.
5.  The asset remains local until a later cleanup or archival policy
    moves it back into cold storage.

This approach does not require the application to understand archives.
It is also more compatible with applications that expect normal files
and perform complex file operations.

It is important to distinguish this from transparent partial-file
streaming: the entire file is restored before normal access proceeds.

### 8.2 Partial on-demand streaming (advanced option)

A more advanced filesystem provider could serve requested ranges of a
file without first extracting the entire file.

For example, an application requests a small range of bytes from a
multi-gigabyte model. The provider locates the corresponding data in the
archive, decompresses the necessary block or blocks, and supplies those
bytes. Later requests can retrieve different ranges.

This would require significant archive-format and filesystem work:

-   Efficient random-access indexes.
-   Independently decompressible blocks or chunks.
-   Mapping logical file offsets to compressed archive data.
-   A cache for decompressed blocks.
-   Correct handling of concurrent reads and repeated requests.
-   Support for seeking, memory mapping, and application-specific access
    patterns.
-   Well-defined behavior when an archive is unavailable or damaged.

A conventional stream of compressed data generally cannot provide
efficient arbitrary byte ranges. SmartPack would need a suitable storage
mode or archive layout for this use case. Existing archive entries may
need to be stored differently to support it.

Even with partial retrieval, some applications may read most or all of a
model during loading. Streaming should therefore be evaluated against
real application access patterns rather than assumed to save time or
bandwidth.

## 9. Platform possibilities

Potential platform technologies include:

-   **Windows:** Projected File System (ProjFS) is worth investigating
    for provider-backed file views and hydration workflows.
-   **Linux:** FUSE provides a way to implement a userspace filesystem.
-   **Other platforms:** Support can be evaluated independently if
    demand justifies it.

These technologies are implementation options, not prerequisites. The
initial storage integration should work without a virtual filesystem.

## 10. Concurrency, safety, and consistency

The integration must account for multiple applications and workflows
accessing the same assets.

Important safeguards include:

-   Prevent duplicate simultaneous restoration of the same asset.
-   Coordinate archive updates and extraction operations.
-   Avoid archiving an asset while it is in use.
-   Avoid deleting or replacing a local file that has changed since it
    was indexed.
-   Use temporary destinations and atomic replacement where practical.
-   Verify archived data before removing original files.
-   Keep the asset index consistent after interrupted operations.
-   Make failures visible and provide a safe recovery path.
-   Avoid treating a stale index entry as proof that an archive still
    exists.

The archive should remain the authoritative source for archived data.
The GenerativeWorkbench index is a catalog of asset locations and state,
and should be recoverable or rebuildable by scanning known archives.

## 11. Suggested implementation phases

  -----------------------------------------------------------------------
  Phase                   Scope                   Priority
  ----------------------- ----------------------- -----------------------
  1                       SmartPack single-file   Essential
                          extraction and archive  
                          listing                 

  2                       SmartPack               Essential
                          machine-readable        
                          interface and           
                          verification            

  3                       GenerativeWorkbench     Essential
                          asset availability      
                          index                   

  4                       Manual archive and      Essential
                          restore operations from 
                          the Workbench           

  5                       Usage tracking and      High
                          suggested archival      
                          candidates              

  6                       Automatic restoration   High
                          when workflows need     
                          archived assets         

  7                       Configurable archival   Medium
                          policies and cache      
                          cleanup                 

  8                       Virtual filesystem with Long-term
                          whole-file hydration    

  9                       Random-access archive   Exploratory
                          storage and partial     
                          streaming               
  -----------------------------------------------------------------------

The first useful milestone is not a virtual filesystem. It is the
ability to archive an asset safely, identify it later, and restore only
that asset when needed.

## 12. Potential use beyond GenerativeWorkbench

This architecture could make SmartPack useful to other applications that
manage large collections of files.

Examples include:

-   Game development tools and asset libraries.
-   Video and audio production environments.
-   Model managers and machine-learning workflows.
-   Backup and archival utilities.
-   Large project repositories.
-   Applications with infrequently used plugins, resources, or datasets.

GenerativeWorkbench would be the first integration and a practical test
case, not the only intended consumer.

## 13. Recommendation

Keep SmartPack and GenerativeWorkbench as independent projects with a
documented integration boundary.

Prioritize single-file extraction, archive inspection, verification, and
a reliable machine-readable interface in SmartPack. Then build an asset
catalog and archive/restore workflow in GenerativeWorkbench.

Treat whole-file on-demand hydration as a later enhancement, and
partial-file streaming as a separate research and development effort.

This approach delivers meaningful storage savings and a useful user
experience early, while preserving a path toward a much more ambitious
storage ecosystem.
