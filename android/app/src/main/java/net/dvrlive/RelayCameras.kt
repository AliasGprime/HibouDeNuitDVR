package net.dvrlive

import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/**
 * The list of the cameras a relay (server/) has, with what it takes to reach each of them directly when the relay is away.
 * It travels sealed: only who knows the password of the relay can read it. Same as windows/src/relay_cameras.cpp.
 */
data class RelayCamera(
    val name: String = "",
    /** "tapo", "xiongmai", "autre", or "swann": a whole DVR. */
    val brand: String = "",
    val host: String = "",
    val port: Int = 554,
    val user: String = "",
    val password: String = "",
    /** Brand "autre" only. */
    val path: String = "",
    /** Brand "swann" only. */
    val channels: Int = 0,
) {
    val isDvr get() = brand == "swann"
    private val usable get() = host.isNotEmpty() && port in 1..65535 &&
        (if (isDvr) channels in 1..16 else brand == "tapo" || brand == "xiongmai" || (brand == "autre" && path.isNotEmpty()))
    override fun toString() = "RelayCamera"   // never lets the password reach a log

    companion object {
        private fun hmac(key: ByteArray, s: ByteArray): ByteArray =
            Mac.getInstance("HmacSHA256").run { init(SecretKeySpec(key, "HmacSHA256")); doFinal(s) }

        /** [key] is MD5(user:realm:password) in hexadecimal. Null if it is not the right one or if something was changed on the way. */
        fun open(sealed: String, key: String, serverNonce: String, clientNonce: String): String? {
            val hex = sealed.trim()
            if (hex.length % 2 != 0 || hex.length < 64 || hex.any { Character.digit(it, 16) < 0 }) return null
            val raw = ByteArray(hex.length / 2) { hex.substring(2 * it, 2 * it + 2).toInt(16).toByte() }
            val k = hmac(key.toByteArray(), "hibou-cameras|$serverNonce|$clientNonce".toByteArray())
            val cipher = hmac(k, "chiffre".toByteArray())
            val text = raw.copyOfRange(32, raw.size)
            if (!java.security.MessageDigest.isEqual(hmac(hmac(k, "sceau".toByteArray()), text), raw.copyOf(32))) return null
            for (i in text.indices step 32) {
                val block = hmac(cipher, (i / 32).toString().toByteArray())
                for (j in 0 until minOf(32, text.size - i)) text[i + j] = (text[i + j].toInt() xor block[j].toInt()).toByte()
            }
            return String(text)
        }

        /** Without what this version cannot use: a kind of camera it does not know, for example. */
        fun parse(text: String): List<RelayCamera>? {
            if (!text.startsWith("cameras ")) return null
            val list = ArrayList<RelayCamera>()
            for (line in text.split('\n')) {
                if (line == "[camera]") { list += RelayCamera(); continue }
                val c = list.lastOrNull() ?: continue
                val v = line.substringAfter('=', "")
                list[list.size - 1] = when (line.substringBefore('=')) {
                    "nom" -> c.copy(name = v)
                    "marque" -> c.copy(brand = v)
                    "adresse" -> c.copy(host = v)
                    "port" -> c.copy(port = v.toIntOrNull() ?: 0)
                    "identifiant" -> c.copy(user = v)
                    "mot_de_passe" -> c.copy(password = v)
                    "chemin" -> c.copy(path = v)
                    "canaux" -> c.copy(channels = v.toIntOrNull() ?: 0)
                    else -> c
                }
            }
            return list.filter { it.usable }
        }
    }
}

/** What a relay answers when asked for its cameras. */
class RelayAnswer(val result: Result, val cameras: List<RelayCamera> = emptyList()) {
    enum class Result { OK, ABSENT, REFUSED, TOO_OLD, FAILED }
}
