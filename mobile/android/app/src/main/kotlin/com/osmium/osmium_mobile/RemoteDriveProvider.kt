package com.osmium.osmium_mobile

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.ParcelFileDescriptor
import android.os.StatFs
import android.provider.DocumentsContract
import android.system.Os
import android.util.Log
import java.io.ByteArrayOutputStream
import java.io.FileInputStream
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import kotlin.math.max
import kotlin.math.min

/**
 * Android SAF (Storage Access Framework) document tree provider serving binary filesystem RPCs
 * to the Windows WinFsp RemoteDriveHost over Osmium's AuxTransferChannel.
 */
class RemoteDriveProvider(private val context: Context) {
    companion object {
        private const val TAG = "OsmiumRemoteDrive"
        private const val PREFS_NAME = "osmium_remote_drive"
        private const val KEY_TREE_URI = "tree_uri"
        private const val KEY_TREE_LABEL = "tree_label"

        private const val OP_STAT = 0x10
        private const val OP_LIST_DIR = 0x11
        private const val OP_READ = 0x12
        private const val OP_WRITE = 0x13
        private const val OP_CREATE = 0x14
        private const val OP_DELETE = 0x15
        private const val OP_RENAME = 0x16
        private const val OP_SET_SIZE = 0x17
        private const val OP_VOLUME_INFO = 0x18
        private const val OP_FLUSH_CLOSE = 0x19

        private const val STATUS_SUCCESS = 0x00000000
        private const val STATUS_END_OF_FILE = 0xC0000011.toInt()
        private const val STATUS_INVALID_PARAMETER = 0xC000000D.toInt()
        private const val STATUS_ACCESS_DENIED = 0xC0000022.toInt()
        private const val STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034.toInt()
        private const val STATUS_OBJECT_NAME_COLLISION = 0xC0000035.toInt()
        private const val STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A.toInt()
        private const val STATUS_DIRECTORY_NOT_EMPTY = 0xC0000101.toInt()
        private const val STATUS_NOT_A_DIRECTORY = 0xC0000103.toInt()
        private const val STATUS_FILE_IS_A_DIRECTORY = 0xC00000BA.toInt()
        private const val STATUS_DEVICE_NOT_CONNECTED = 0xC000009D.toInt()
        private const val STATUS_UNEXPECTED_IO_ERROR = 0xC00000E9.toInt()

        private const val HEADER_SIZE = 9
        private const val MAX_OPEN_CHANNELS = 8
        private const val DEFAULT_TOTAL_BYTES = 64L * 1024L * 1024L * 1024L
        private const val DEFAULT_FREE_BYTES = 32L * 1024L * 1024L * 1024L

        private val DOC_PROJECTION = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED,
            DocumentsContract.Document.COLUMN_FLAGS,
        )
    }

    data class DocMeta(
        val docId: String,
        val name: String,
        val isDir: Boolean,
        val size: Long,
        val mtimeMs: Long,
        val readOnly: Boolean,
    )

    private class OpenChannel(
        val key: String,
        val pfd: ParcelFileDescriptor,
        val readChannel: FileChannel,
        val writeChannel: FileChannel?,
        var lastUsedMs: Long,
    ) {
        val writable: Boolean get() = writeChannel != null

        fun closeQuietly() {
            try {
                writeChannel?.force(false)
            } catch (_: Exception) {
            }
            try {
                writeChannel?.close()
            } catch (_: Exception) {
            }
            try {
                readChannel.close()
            } catch (_: Exception) {
            }
            try {
                pfd.close()
            } catch (_: Exception) {
            }
        }
    }

    private val ioExecutor = Executors.newFixedThreadPool(6)
    private val pathCache = ConcurrentHashMap<String, DocMeta>()
    private val openLock = Any()
    private val openChannels = LinkedHashMap<String, OpenChannel>(16, 0.75f, true)

    @Volatile
    private var activeTreeUri: Uri? = null

    @Volatile
    private var activeRootDocId: String? = null

    @Volatile
    private var activeLabel: String = "Osmium USB"

    fun createPickFolderIntent(): Intent {
        return Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(
                Intent.FLAG_GRANT_READ_URI_PERMISSION or
                    Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PREFIX_URI_PERMISSION
            )
        }
    }

    fun savePickedTree(treeUri: Uri): Map<String, Any> {
        val resolver = context.contentResolver
        try {
            resolver.takePersistableUriPermission(
                treeUri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            )
        } catch (_: Exception) {
            try {
                resolver.takePersistableUriPermission(treeUri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            } catch (_: Exception) {
            }
        }

        val label = resolveFriendlyLabel(treeUri)
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        prefs.edit()
            .putString(KEY_TREE_URI, treeUri.toString())
            .putString(KEY_TREE_LABEL, label)
            .apply()

        setActiveTreeUri(treeUri.toString())
        val (total, free) = queryVolumeSpace(treeUri)
        return mapOf(
            "uri" to treeUri.toString(),
            "label" to label,
            "totalBytes" to total,
            "freeBytes" to free,
        )
    }

    fun getSavedTree(): Map<String, Any>? {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val uriStr = prefs.getString(KEY_TREE_URI, null)?.takeIf { it.isNotBlank() } ?: return null
        val uri = Uri.parse(uriStr)
        if (!isTreeAccessible(uri)) return null
        val label = prefs.getString(KEY_TREE_LABEL, null)?.takeIf { it.isNotBlank() }
            ?: resolveFriendlyLabel(uri)
        val (total, free) = queryVolumeSpace(uri)
        return mapOf(
            "uri" to uriStr,
            "label" to label,
            "totalBytes" to total,
            "freeBytes" to free,
        )
    }

    fun setActiveTreeUri(uriString: String?): Boolean {
        closeAllChannels()
        pathCache.clear()
        if (uriString.isNullOrBlank()) {
            activeTreeUri = null
            activeRootDocId = null
            return true
        }
        return try {
            val uri = Uri.parse(uriString)
            val rootId = DocumentsContract.getTreeDocumentId(uri)
            if (!isTreeAccessible(uri)) {
                activeTreeUri = null
                activeRootDocId = null
                false
            } else {
                activeTreeUri = uri
                activeRootDocId = rootId
                activeLabel = resolveFriendlyLabel(uri)
                true
            }
        } catch (e: Exception) {
            Log.w(TAG, "setActiveTreeUri failed: ${e.message}")
            activeTreeUri = null
            activeRootDocId = null
            false
        }
    }

    fun handleRpcAsync(request: ByteArray, callback: (ByteArray?) -> Unit) {
        ioExecutor.execute {
            try {
                callback(handleRpcSync(request))
            } catch (e: Exception) {
                Log.w(TAG, "RPC exception: ${e.message}")
                if (request.size >= HEADER_SIZE) {
                    val reqId = ByteBuffer.wrap(request, 1, 4).order(ByteOrder.LITTLE_ENDIAN).int
                    callback(buildResponse(request[0].toInt() and 0xFF, reqId, STATUS_UNEXPECTED_IO_ERROR, ByteArray(0)))
                } else {
                    callback(null)
                }
            }
        }
    }

    private fun handleRpcSync(request: ByteArray): ByteArray? {
        if (request.size < HEADER_SIZE) return null
        val op = request[0].toInt() and 0xFF
        val reqId = ByteBuffer.wrap(request, 1, 4).order(ByteOrder.LITTLE_ENDIAN).int
        val payload = if (request.size > HEADER_SIZE) {
            request.copyOfRange(HEADER_SIZE, request.size)
        } else {
            ByteArray(0)
        }

        val treeUri = activeTreeUri
        val rootDocId = activeRootDocId
        if (treeUri == null || rootDocId == null) {
            return if (reqId == 0) null
            else buildResponse(op, reqId, STATUS_DEVICE_NOT_CONNECTED, ByteArray(0))
        }

        return when (op) {
            OP_STAT -> handleStat(treeUri, rootDocId, reqId, payload)
            OP_LIST_DIR -> handleListDir(treeUri, rootDocId, reqId, payload)
            OP_READ -> handleRead(treeUri, rootDocId, reqId, payload)
            OP_WRITE -> handleWrite(treeUri, rootDocId, reqId, payload)
            OP_CREATE -> handleCreate(treeUri, rootDocId, reqId, payload)
            OP_DELETE -> handleDelete(treeUri, rootDocId, reqId, payload)
            OP_RENAME -> handleRename(treeUri, rootDocId, reqId, payload)
            OP_SET_SIZE -> handleSetSize(treeUri, rootDocId, reqId, payload)
            OP_VOLUME_INFO -> handleVolumeInfo(treeUri, reqId)
            OP_FLUSH_CLOSE -> {
                val rel = normalizeRelPath(String(payload, Charsets.UTF_8))
                closeChannelForPath(rel)
                if (reqId == 0) null else buildResponse(op, reqId, STATUS_SUCCESS, ByteArray(0))
            }
            else -> if (reqId == 0) null else buildResponse(op, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        }
    }

    // -------------------------------------------------------------------------
    // RPC Handlers
    // -------------------------------------------------------------------------

    private fun handleStat(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        val rel = normalizeRelPath(String(payload, Charsets.UTF_8))
        val meta = resolveMeta(treeUri, rootDocId, rel)
            ?: return buildResponse(OP_STAT, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))
        return buildResponse(OP_STAT, reqId, STATUS_SUCCESS, encodeMeta(meta))
    }

    private fun handleListDir(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        val rel = normalizeRelPath(String(payload, Charsets.UTF_8))
        val dirMeta = resolveMeta(treeUri, rootDocId, rel)
            ?: return buildResponse(OP_LIST_DIR, reqId, STATUS_OBJECT_PATH_NOT_FOUND, ByteArray(0))
        if (!dirMeta.isDir) {
            return buildResponse(OP_LIST_DIR, reqId, STATUS_NOT_A_DIRECTORY, ByteArray(0))
        }

        val children = queryChildren(treeUri, dirMeta.docId)
            ?: return buildResponse(OP_LIST_DIR, reqId, STATUS_UNEXPECTED_IO_ERROR, ByteArray(0))

        // Populate path cache for immediate subsequent STAT/OPEN calls from Windows Explorer.
        for (child in children) {
            val childRel = if (rel.isEmpty()) child.name else "$rel/${child.name}"
            pathCache[cacheKey(childRel)] = child
        }

        val out = ByteArrayOutputStream(max(64, children.size * 48))
        val hdr = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(children.size)
        out.write(hdr.array())
        val entryHdr = ByteBuffer.allocate(28).order(ByteOrder.LITTLE_ENDIAN)
        for (child in children) {
            val nameBytes = child.name.toByteArray(Charsets.UTF_8)
            if (nameBytes.size > 65535) continue
            entryHdr.clear()
            entryHdr.put(if (child.isDir) 1 else 0)
            entryHdr.put(if (child.readOnly) 1 else 0)
            entryHdr.putLong(child.size)
            entryHdr.putLong(child.mtimeMs)
            entryHdr.putLong(child.mtimeMs)
            entryHdr.putShort(nameBytes.size.toShort())
            out.write(entryHdr.array())
            out.write(nameBytes)
        }
        return buildResponse(OP_LIST_DIR, reqId, STATUS_SUCCESS, out.toByteArray())
    }

    private fun handleRead(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        if (payload.size < 12) return buildResponse(OP_READ, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
        val offset = bb.long
        val length = bb.int.coerceIn(0, 256 * 1024)
        val rel = normalizeRelPath(String(payload, 12, payload.size - 12, Charsets.UTF_8))

        val meta = resolveMeta(treeUri, rootDocId, rel)
            ?: return buildResponse(OP_READ, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))
        if (meta.isDir) return buildResponse(OP_READ, reqId, STATUS_FILE_IS_A_DIRECTORY, ByteArray(0))
        if (length == 0) return buildResponse(OP_READ, reqId, STATUS_SUCCESS, ByteArray(0))

        val oc = getOrOpenChannel(treeUri, rel, meta.docId, wantWrite = false)
            ?: return buildResponse(OP_READ, reqId, STATUS_ACCESS_DENIED, ByteArray(0))

        synchronized(oc) {
            return try {
                val fileSize = oc.readChannel.size()
                if (offset < 0L || offset >= fileSize) {
                    buildResponse(OP_READ, reqId, STATUS_END_OF_FILE, ByteArray(0))
                } else {
                    val toRead = min(length.toLong(), fileSize - offset).toInt()
                    val buf = ByteBuffer.allocate(toRead)
                    var pos = offset
                    while (buf.hasRemaining()) {
                        val n = oc.readChannel.read(buf, pos)
                        if (n <= 0) break
                        pos += n
                    }
                    val actual = buf.position()
                    if (actual <= 0) {
                        buildResponse(OP_READ, reqId, STATUS_END_OF_FILE, ByteArray(0))
                    } else {
                        val data = if (actual == toRead) buf.array() else buf.array().copyOf(actual)
                        buildResponse(OP_READ, reqId, STATUS_SUCCESS, data)
                    }
                }
            } catch (e: Exception) {
                Log.w(TAG, "READ failed ($rel): ${e.message}")
                closeChannelForPath(rel)
                buildResponse(OP_READ, reqId, STATUS_UNEXPECTED_IO_ERROR, ByteArray(0))
            }
        }
    }

    private fun handleWrite(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        if (payload.size < 11) return buildResponse(OP_WRITE, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
        val offset = bb.long
        val flags = bb.get().toInt() and 0xFF
        val pathLen = bb.short.toInt() and 0xFFFF
        if (11 + pathLen > payload.size) {
            return buildResponse(OP_WRITE, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        }
        val rel = normalizeRelPath(String(payload, 11, pathLen, Charsets.UTF_8))
        val dataOff = 11 + pathLen
        val dataLen = payload.size - dataOff
        val writeToEof = (flags and 0x02) != 0

        val meta = resolveMeta(treeUri, rootDocId, rel)
            ?: return buildResponse(OP_WRITE, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))
        if (meta.isDir) return buildResponse(OP_WRITE, reqId, STATUS_FILE_IS_A_DIRECTORY, ByteArray(0))

        val oc = getOrOpenChannel(treeUri, rel, meta.docId, wantWrite = true)
            ?: return buildResponse(OP_WRITE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
        val wch = oc.writeChannel ?: return buildResponse(OP_WRITE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))

        synchronized(oc) {
            return try {
                var pos = if (writeToEof) wch.size() else max(0L, offset)
                val buf = ByteBuffer.wrap(payload, dataOff, dataLen)
                var written = 0
                while (buf.hasRemaining()) {
                    val n = wch.write(buf, pos)
                    if (n <= 0) break
                    pos += n
                    written += n
                }
                val newSize = wch.size()
                val nowMs = System.currentTimeMillis()
                pathCache[cacheKey(rel)] = meta.copy(size = newSize, mtimeMs = nowMs)

                val resp = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN)
                    .putInt(written)
                    .putLong(newSize)
                    .putLong(nowMs)
                    .array()
                buildResponse(OP_WRITE, reqId, STATUS_SUCCESS, resp)
            } catch (e: Exception) {
                Log.w(TAG, "WRITE failed ($rel): ${e.message}")
                closeChannelForPath(rel)
                buildResponse(OP_WRITE, reqId, STATUS_UNEXPECTED_IO_ERROR, ByteArray(0))
            }
        }
    }

    private fun handleCreate(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        if (payload.size < 3) return buildResponse(OP_CREATE, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val isDir = payload[0].toInt() != 0
        val overwrite = payload[1].toInt() != 0
        val rel = normalizeRelPath(String(payload, 2, payload.size - 2, Charsets.UTF_8))
        if (rel.isEmpty()) return buildResponse(OP_CREATE, reqId, STATUS_OBJECT_NAME_COLLISION, ByteArray(0))

        val existing = resolveMeta(treeUri, rootDocId, rel, bypassCache = true)
        if (existing != null) {
            if (!overwrite) {
                return buildResponse(OP_CREATE, reqId, STATUS_OBJECT_NAME_COLLISION, ByteArray(0))
            }
            if (existing.isDir != isDir) {
                return buildResponse(OP_CREATE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
            }
            if (!isDir) {
                closeChannelForPath(rel)
                truncateDoc(treeUri, existing.docId, 0L)
                val updated = existing.copy(size = 0L, mtimeMs = System.currentTimeMillis())
                pathCache[cacheKey(rel)] = updated
                return buildResponse(OP_CREATE, reqId, STATUS_SUCCESS, encodeMeta(updated))
            }
            return buildResponse(OP_CREATE, reqId, STATUS_SUCCESS, encodeMeta(existing))
        }

        val (parentRel, name) = splitParentAndName(rel)
        val parentMeta = resolveMeta(treeUri, rootDocId, parentRel)
            ?: return buildResponse(OP_CREATE, reqId, STATUS_OBJECT_PATH_NOT_FOUND, ByteArray(0))
        if (!parentMeta.isDir) {
            return buildResponse(OP_CREATE, reqId, STATUS_NOT_A_DIRECTORY, ByteArray(0))
        }

        return try {
            val parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentMeta.docId)
            val mime = if (isDir) DocumentsContract.Document.MIME_TYPE_DIR else "application/octet-stream"
            val createdUri = DocumentsContract.createDocument(context.contentResolver, parentUri, mime, name)
                ?: return buildResponse(OP_CREATE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))

            var createdDocId = DocumentsContract.getDocumentId(createdUri)
            var createdMeta = queryDocumentMeta(treeUri, createdDocId)

            // Guard against SAF providers appending a duplicate extension to the display name.
            if (createdMeta != null && !createdMeta.name.equals(name, ignoreCase = true)) {
                try {
                    val renamed = DocumentsContract.renameDocument(context.contentResolver, createdUri, name)
                    if (renamed != null) {
                        createdDocId = DocumentsContract.getDocumentId(renamed)
                        createdMeta = queryDocumentMeta(treeUri, createdDocId)
                    }
                } catch (_: Exception) {
                }
            }

            val finalMeta = createdMeta ?: DocMeta(
                docId = createdDocId,
                name = name,
                isDir = isDir,
                size = 0L,
                mtimeMs = System.currentTimeMillis(),
                readOnly = false,
            )
            pathCache[cacheKey(rel)] = finalMeta
            buildResponse(OP_CREATE, reqId, STATUS_SUCCESS, encodeMeta(finalMeta))
        } catch (e: Exception) {
            Log.w(TAG, "CREATE failed ($rel): ${e.message}")
            buildResponse(OP_CREATE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
        }
    }

    private fun handleDelete(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        val rel = normalizeRelPath(String(payload, Charsets.UTF_8))
        if (rel.isEmpty()) return buildResponse(OP_DELETE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))

        val meta = resolveMeta(treeUri, rootDocId, rel, bypassCache = true)
            ?: return buildResponse(OP_DELETE, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))

        if (meta.isDir) {
            val children = queryChildren(treeUri, meta.docId)
            if (children != null && children.isNotEmpty()) {
                return buildResponse(OP_DELETE, reqId, STATUS_DIRECTORY_NOT_EMPTY, ByteArray(0))
            }
        }

        closeChannelForPath(rel)
        return try {
            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, meta.docId)
            val ok = DocumentsContract.deleteDocument(context.contentResolver, docUri)
            invalidateCacheSubtree(rel)
            buildResponse(OP_DELETE, reqId, if (ok) STATUS_SUCCESS else STATUS_ACCESS_DENIED, ByteArray(0))
        } catch (e: Exception) {
            Log.w(TAG, "DELETE failed ($rel): ${e.message}")
            buildResponse(OP_DELETE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
        }
    }

    private fun handleRename(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        if (payload.size < 5) return buildResponse(OP_RENAME, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
        val replaceIfExists = bb.get().toInt() != 0
        val oldLen = bb.short.toInt() and 0xFFFF
        if (3 + oldLen + 2 > payload.size) return buildResponse(OP_RENAME, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val oldRel = normalizeRelPath(String(payload, 3, oldLen, Charsets.UTF_8))
        val newLen = ByteBuffer.wrap(payload, 3 + oldLen, 2).order(ByteOrder.LITTLE_ENDIAN).short.toInt() and 0xFFFF
        if (5 + oldLen + newLen > payload.size) return buildResponse(OP_RENAME, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val newRel = normalizeRelPath(String(payload, 5 + oldLen, newLen, Charsets.UTF_8))

        if (oldRel.isEmpty() || newRel.isEmpty()) {
            return buildResponse(OP_RENAME, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        }
        if (oldRel == newRel) return buildResponse(OP_RENAME, reqId, STATUS_SUCCESS, ByteArray(0))

        val srcMeta = resolveMeta(treeUri, rootDocId, oldRel, bypassCache = true)
            ?: return buildResponse(OP_RENAME, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))

        val dstExisting = resolveMeta(treeUri, rootDocId, newRel, bypassCache = true)
        if (dstExisting != null && !oldRel.equals(newRel, ignoreCase = true)) {
            if (!replaceIfExists) {
                return buildResponse(OP_RENAME, reqId, STATUS_OBJECT_NAME_COLLISION, ByteArray(0))
            }
            closeChannelForPath(newRel)
            try {
                val dstUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, dstExisting.docId)
                DocumentsContract.deleteDocument(context.contentResolver, dstUri)
            } catch (_: Exception) {
            }
        }

        closeChannelForPath(oldRel)
        val (oldParentRel, _) = splitParentAndName(oldRel)
        val (newParentRel, newName) = splitParentAndName(newRel)

        return try {
            var curUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, srcMeta.docId)
            if (oldParentRel.equals(newParentRel, ignoreCase = true)) {
                val renamed = DocumentsContract.renameDocument(context.contentResolver, curUri, newName)
                invalidateCacheSubtree(oldRel)
                invalidateCacheSubtree(newRel)
                buildResponse(OP_RENAME, reqId, if (renamed != null) STATUS_SUCCESS else STATUS_ACCESS_DENIED, ByteArray(0))
            } else {
                val oldParentMeta = resolveMeta(treeUri, rootDocId, oldParentRel)
                    ?: return buildResponse(OP_RENAME, reqId, STATUS_OBJECT_PATH_NOT_FOUND, ByteArray(0))
                val newParentMeta = resolveMeta(treeUri, rootDocId, newParentRel)
                    ?: return buildResponse(OP_RENAME, reqId, STATUS_OBJECT_PATH_NOT_FOUND, ByteArray(0))
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                    val srcParentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, oldParentMeta.docId)
                    val dstParentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, newParentMeta.docId)
                    val moved = DocumentsContract.moveDocument(context.contentResolver, curUri, srcParentUri, dstParentUri)
                    if (moved != null) {
                        curUri = moved
                        val movedName = queryDocumentMeta(treeUri, DocumentsContract.getDocumentId(curUri))?.name
                        if (movedName != null && movedName != newName) {
                            DocumentsContract.renameDocument(context.contentResolver, curUri, newName)
                        }
                        invalidateCacheSubtree(oldRel)
                        invalidateCacheSubtree(newRel)
                        return buildResponse(OP_RENAME, reqId, STATUS_SUCCESS, ByteArray(0))
                    }
                }
                buildResponse(OP_RENAME, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
            }
        } catch (e: Exception) {
            Log.w(TAG, "RENAME failed ($oldRel -> $newRel): ${e.message}")
            buildResponse(OP_RENAME, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
        }
    }

    private fun handleSetSize(treeUri: Uri, rootDocId: String, reqId: Int, payload: ByteArray): ByteArray {
        if (payload.size < 9) return buildResponse(OP_SET_SIZE, reqId, STATUS_INVALID_PARAMETER, ByteArray(0))
        val newSize = max(0L, ByteBuffer.wrap(payload, 0, 8).order(ByteOrder.LITTLE_ENDIAN).long)
        val rel = normalizeRelPath(String(payload, 8, payload.size - 8, Charsets.UTF_8))

        val meta = resolveMeta(treeUri, rootDocId, rel)
            ?: return buildResponse(OP_SET_SIZE, reqId, STATUS_OBJECT_NAME_NOT_FOUND, ByteArray(0))
        if (meta.isDir) return buildResponse(OP_SET_SIZE, reqId, STATUS_FILE_IS_A_DIRECTORY, ByteArray(0))

        val oc = getOrOpenChannel(treeUri, rel, meta.docId, wantWrite = true)
            ?: return buildResponse(OP_SET_SIZE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))
        val wch = oc.writeChannel ?: return buildResponse(OP_SET_SIZE, reqId, STATUS_ACCESS_DENIED, ByteArray(0))

        synchronized(oc) {
            return try {
                val curSize = wch.size()
                if (newSize < curSize) {
                    wch.truncate(newSize)
                } else if (newSize > curSize) {
                    wch.write(ByteBuffer.wrap(byteArrayOf(0)), newSize - 1)
                }
                val updated = meta.copy(size = wch.size(), mtimeMs = System.currentTimeMillis())
                pathCache[cacheKey(rel)] = updated
                buildResponse(OP_SET_SIZE, reqId, STATUS_SUCCESS, encodeMeta(updated))
            } catch (e: Exception) {
                Log.w(TAG, "SET_SIZE failed ($rel -> $newSize): ${e.message}")
                closeChannelForPath(rel)
                buildResponse(OP_SET_SIZE, reqId, STATUS_UNEXPECTED_IO_ERROR, ByteArray(0))
            }
        }
    }

    private fun handleVolumeInfo(treeUri: Uri, reqId: Int): ByteArray {
        val (total, free) = queryVolumeSpace(treeUri)
        val resp = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN)
            .putLong(total)
            .putLong(free)
            .array()
        return buildResponse(OP_VOLUME_INFO, reqId, STATUS_SUCCESS, resp)
    }

    // -------------------------------------------------------------------------
    // SAF Resolution, Channel Cache, and Helpers
    // -------------------------------------------------------------------------

    private fun resolveMeta(
        treeUri: Uri,
        rootDocId: String,
        relPath: String,
        bypassCache: Boolean = false
    ): DocMeta? {
        if (relPath.isEmpty()) {
            return queryDocumentMeta(treeUri, rootDocId) ?: DocMeta(
                docId = rootDocId,
                name = "",
                isDir = true,
                size = 0L,
                mtimeMs = System.currentTimeMillis(),
                readOnly = false,
            )
        }

        val key = cacheKey(relPath)
        if (!bypassCache) {
            val cached = pathCache[key]
            if (cached != null) return cached
        }

        val parts = relPath.split('/').filter { it.isNotEmpty() }
        var curDocId = rootDocId
        var curPath = ""
        var curMeta: DocMeta? = null

        for (i in parts.indices) {
            val seg = parts[i]
            curPath = if (curPath.isEmpty()) seg else "$curPath/$seg"
            val segKey = cacheKey(curPath)
            val hit = if (bypassCache && i == parts.lastIndex) null else pathCache[segKey]
            if (hit != null) {
                curMeta = hit
                curDocId = hit.docId
                continue
            }

            val children = queryChildren(treeUri, curDocId) ?: return null
            var matched: DocMeta? = null
            for (child in children) {
                val childPath = if (i == 0) child.name else "${curPath.substringBeforeLast('/')}/${child.name}"
                pathCache[cacheKey(childPath)] = child
                if (child.name.equals(seg, ignoreCase = true)) {
                    matched = child
                }
            }
            if (matched == null) {
                pathCache.remove(segKey)
                return null
            }
            curMeta = matched
            curDocId = matched.docId
        }
        return curMeta
    }

    private fun queryDocumentMeta(treeUri: Uri, docId: String): DocMeta? {
        val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
        return try {
            context.contentResolver.query(docUri, DOC_PROJECTION, null, null, null)?.use { c ->
                if (!c.moveToFirst()) return null
                readCursorMeta(c)
            }
        } catch (_: Exception) {
            null
        }
    }

    private fun queryChildren(treeUri: Uri, parentDocId: String): List<DocMeta>? {
        val childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId)
        return try {
            context.contentResolver.query(childrenUri, DOC_PROJECTION, null, null, null)?.use { c ->
                val list = ArrayList<DocMeta>(c.count.coerceAtLeast(0))
                while (c.moveToNext()) {
                    readCursorMeta(c)?.let { list.add(it) }
                }
                list
            }
        } catch (e: Exception) {
            Log.w(TAG, "queryChildren($parentDocId) failed: ${e.message}")
            null
        }
    }

    private fun readCursorMeta(c: android.database.Cursor): DocMeta? {
        val docId = c.getString(0) ?: return null
        val name = c.getString(1) ?: return null
        val mime = c.getString(2) ?: ""
        val size = if (c.isNull(3)) 0L else c.getLong(3)
        val mtime = if (c.isNull(4)) System.currentTimeMillis() else c.getLong(4)
        val flags = if (c.isNull(5)) 0 else c.getInt(5)
        val isDir = mime == DocumentsContract.Document.MIME_TYPE_DIR
        val canWrite = isDir || (flags and DocumentsContract.Document.FLAG_SUPPORTS_WRITE) != 0
        return DocMeta(
            docId = docId,
            name = name,
            isDir = isDir,
            size = if (isDir) 0L else max(0L, size),
            mtimeMs = mtime,
            readOnly = !canWrite,
        )
    }

    private fun getOrOpenChannel(
        treeUri: Uri,
        relPath: String,
        docId: String,
        wantWrite: Boolean
    ): OpenChannel? {
        val key = cacheKey(relPath)
        synchronized(openLock) {
            val existing = openChannels[key]
            if (existing != null) {
                if (!wantWrite || existing.writable) {
                    existing.lastUsedMs = System.currentTimeMillis()
                    return existing
                }
                openChannels.remove(key)
                existing.closeQuietly()
            }

            while (openChannels.size >= MAX_OPEN_CHANNELS) {
                val eldestKey = openChannels.keys.firstOrNull() ?: break
                openChannels.remove(eldestKey)?.closeQuietly()
            }

            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            val pfd = try {
                if (wantWrite) {
                    context.contentResolver.openFileDescriptor(docUri, "rw")
                        ?: context.contentResolver.openFileDescriptor(docUri, "w")
                } else {
                    context.contentResolver.openFileDescriptor(docUri, "r")
                }
            } catch (e: Exception) {
                Log.w(TAG, "openFileDescriptor($relPath, write=$wantWrite) failed: ${e.message}")
                null
            } ?: return null

            val readChannel: FileChannel
            val writeChannel: FileChannel?
            try {
                readChannel = FileInputStream(pfd.fileDescriptor).channel
                writeChannel = if (wantWrite) FileOutputStream(pfd.fileDescriptor).channel else null
            } catch (e: Exception) {
                try {
                    pfd.close()
                } catch (_: Exception) {
                }
                return null
            }

            val oc = OpenChannel(key, pfd, readChannel, writeChannel, System.currentTimeMillis())
            openChannels[key] = oc
            return oc
        }
    }

    private fun truncateDoc(treeUri: Uri, docId: String, newSize: Long) {
        try {
            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            context.contentResolver.openFileDescriptor(docUri, "rw")?.use { pfd ->
                FileOutputStream(pfd.fileDescriptor).channel.use { ch ->
                    ch.truncate(newSize)
                }
            }
        } catch (_: Exception) {
        }
    }

    private fun closeChannelForPath(relPath: String) {
        val key = cacheKey(relPath)
        synchronized(openLock) {
            openChannels.remove(key)?.closeQuietly()
        }
    }

    private fun closeAllChannels() {
        synchronized(openLock) {
            for (oc in openChannels.values) {
                oc.closeQuietly()
            }
            openChannels.clear()
        }
    }

    private fun invalidateCacheSubtree(relPath: String) {
        val key = cacheKey(relPath)
        val prefix = "$key/"
        val it = pathCache.keys.iterator()
        while (it.hasNext()) {
            val k = it.next()
            if (k == key || k.startsWith(prefix)) {
                it.remove()
            }
        }
    }

    private fun isTreeAccessible(treeUri: Uri): Boolean {
        return try {
            val rootId = DocumentsContract.getTreeDocumentId(treeUri)
            queryDocumentMeta(treeUri, rootId) != null
        } catch (_: Exception) {
            false
        }
    }

    private fun resolveFriendlyLabel(treeUri: Uri): String {
        return try {
            val rootId = DocumentsContract.getTreeDocumentId(treeUri)
            val meta = queryDocumentMeta(treeUri, rootId)
            val rawName = meta?.name?.trim().orEmpty()
            when {
                rootId.startsWith("primary:") -> {
                    val sub = rootId.removePrefix("primary:").trim('/')
                    if (sub.isEmpty()) "平板内部存储" else sub.substringAfterLast('/')
                }
                rawName.isNotEmpty() && !rawName.equals("primary", ignoreCase = true) -> {
                    rawName.take(32)
                }
                else -> {
                    val vol = rootId.substringBefore(':').trim()
                    if (vol.isNotEmpty()) "USB ($vol)".take(32) else "Osmium USB"
                }
            }
        } catch (_: Exception) {
            "Osmium USB"
        }
    }

    private fun queryVolumeSpace(treeUri: Uri): Pair<Long, Long> {
        // 1) Try fstatvfs on an open channel if one is active.
        synchronized(openLock) {
            openChannels.values.firstOrNull()?.let { oc ->
                try {
                    val st = Os.fstatvfs(oc.pfd.fileDescriptor)
                    val total = st.f_blocks * st.f_frsize
                    val free = st.f_bavail * st.f_frsize
                    if (total > 0L) return total to max(0L, free)
                } catch (_: Exception) {
                }
            }
        }

        // 2) Try StatFs for primary storage or direct /storage/<volume> path.
        try {
            val rootId = DocumentsContract.getTreeDocumentId(treeUri)
            val vol = rootId.substringBefore(':')
            val fsPath = if (vol == "primary") "/storage/emulated/0" else "/storage/$vol"
            val stat = StatFs(fsPath)
            val total = stat.totalBytes
            val free = stat.availableBytes
            if (total > 0L) return total to max(0L, free)
        } catch (_: Exception) {
        }

        return DEFAULT_TOTAL_BYTES to DEFAULT_FREE_BYTES
    }

    private fun encodeMeta(meta: DocMeta): ByteArray {
        return ByteBuffer.allocate(28).order(ByteOrder.LITTLE_ENDIAN)
            .put(1) // exists
            .put(if (meta.isDir) 1 else 0)
            .put(if (meta.readOnly) 1 else 0)
            .put(0) // reserved
            .putLong(meta.size)
            .putLong(meta.mtimeMs)
            .putLong(meta.mtimeMs)
            .array()
    }

    private fun buildResponse(op: Int, reqId: Int, status: Int, payload: ByteArray): ByteArray {
        val out = ByteArray(HEADER_SIZE + payload.size)
        out[0] = (op or 0x80).toByte()
        ByteBuffer.wrap(out, 1, 8).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(reqId)
            .putInt(status)
        if (payload.isNotEmpty()) {
            System.arraycopy(payload, 0, out, HEADER_SIZE, payload.size)
        }
        return out
    }

    private fun normalizeRelPath(raw: String): String {
        return raw.replace('\\', '/').trim('/').replace(Regex("/+"), "/")
    }

    private fun splitParentAndName(relPath: String): Pair<String, String> {
        val idx = relPath.lastIndexOf('/')
        return if (idx < 0) "" to relPath else relPath.substring(0, idx) to relPath.substring(idx + 1)
    }

    private fun cacheKey(relPath: String): String = relPath.lowercase(Locale.ROOT)

    fun dispose() {
        closeAllChannels()
        pathCache.clear()
        ioExecutor.shutdownNow()
    }
}
