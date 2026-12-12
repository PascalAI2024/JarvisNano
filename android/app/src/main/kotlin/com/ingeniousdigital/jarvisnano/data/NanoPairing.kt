package com.ingeniousdigital.jarvisnano.data

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.net.Inet4Address
import java.net.InetAddress
import java.security.KeyStore
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

// No URL paths, user info, search domains, public IPs or ambiguous numeric forms.
private val mdnsName = Regex("[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\\.local")
private val ipv4 = Regex("(?:[0-9]{1,3}\\.){3}[0-9]{1,3}")

internal fun nanoHost(input: String): String {
    fun invalid(): Nothing = throw NanoException("Use a private IPv4 address or a .local device name.")
    val address = input.trim().lowercase().removePrefix("http://").removeSuffix("/")
    val name = address.substringBefore(':')
    if (!mdnsName.matches(name)) {
        if (!ipv4.matches(name)) invalid()
        val bytes = name.split('.').map {
            val n = it.toInt()
            if (n > 255 || n.toString() != it) invalid()
            n.toByte()
        }.toByteArray()
        if (!isNanoAddress(InetAddress.getByAddress(bytes))) invalid()
    }
    if (address == name) return name
    val suffix = address.substringAfter(':')
    val port = suffix.toIntOrNull() ?: invalid()
    if (port !in 1..65535 || suffix != port.toString()) invalid()
    return if (port == 80) name else "$name:$port"
}

internal fun isNanoAddress(address: InetAddress): Boolean =
    address is Inet4Address && address.isSiteLocalAddress

internal interface NanoPairing {
    val host: String
    fun token(host: String): String
    fun replace(host: String, token: String)
    fun clear()
}

/** One paired destination. The host and port are authenticated with the ciphertext.
 * Changing a discovered or manually entered address cannot migrate a credential. */
internal class AndroidNanoPairing(context: Context) : NanoPairing {
    private val prefs = context.getSharedPreferences("nano_pairing", Context.MODE_PRIVATE)
    private val alias = "nano.pairing.v1"
    private val keys by lazy { KeyStore.getInstance("AndroidKeyStore").apply { load(null) } }
    override val host: String get() = prefs.getString("host", null).orEmpty()

    override fun token(host: String): String {
        check(host == this.host)
        val key = keys.getKey(alias, null) as SecretKey
        val encrypted = Base64.getDecoder().decode(prefs.getString("sealed", null).orEmpty())
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, encrypted, 0, 12))
        cipher.updateAAD(host.encodeToByteArray())
        return cipher.doFinal(encrypted, 12, encrypted.size - 12).decodeToString()
    }

    override fun replace(host: String, token: String) {
        val key = keys.getKey(alias, null) as? SecretKey ?: run {
            val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
            val purposes = KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
            generator.init(
                KeyGenParameterSpec.Builder(alias, purposes)
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .build()
            )
            generator.generateKey()
        }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key)
        check(cipher.iv.size == 12)
        cipher.updateAAD(host.encodeToByteArray())
        val sealedBytes = cipher.iv + cipher.doFinal(token.encodeToByteArray())
        check(prefs.edit().putString("host", host)
            .putString("sealed", Base64.getEncoder().encodeToString(sealedBytes)).commit())
    }

    override fun clear() {
        check(prefs.edit().clear().commit())
        keys.deleteEntry(alias)
    }
}
