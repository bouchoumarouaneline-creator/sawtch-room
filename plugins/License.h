// SAWTCH - licence offline : cle signee RSA-2048 (l'email du client est dans la cle).
// Sans cle valide, les plugins laissent passer le son sans traitement (bypass).
// La cle PRIVEE n'est jamais dans ce depot : elle sert uniquement a tools/make_license.py.
#pragma once

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>
#include <atomic>
#include <cstring>

#include "LicensePublicKey.h"

namespace sawtchlic
{
// Cle = "SAWTCH1." + email(hex UTF-8) + "." + signature(hex). Signature = SHA256(kTag + email)^d mod n.
inline bool verifyKey (const juce::String& keyText, juce::String& emailOut)
{
    const auto key = keyText.removeCharacters (" \t\r\n");
    const auto parts = juce::StringArray::fromTokens (key, ".", "");
    if (parts.size() != 3 || parts[0] != "SAWTCH1")
        return false;

    const juce::String hexChars ("0123456789abcdefABCDEF");
    const auto& eh = parts[1];
    const auto& sh = parts[2];
    if (eh.isEmpty() || (eh.length() % 2) != 0 || eh.length() > 400 || ! eh.containsOnly (hexChars))
        return false;
    if (sh.isEmpty() || sh.length() > 520 || ! sh.containsOnly (hexChars))
        return false;

    juce::MemoryBlock mb;
    mb.loadFromHexString (eh);
    const auto email = juce::String::fromUTF8 (static_cast<const char*> (mb.getData()), (int) mb.getSize()).trim().toLowerCase();
    if (email.isEmpty())
        return false;

    juce::BigInteger n, e, s, m;
    n.parseString (kModulusHex, 16);
    e.parseString (kExponentHex, 16);
    s.parseString (sh, 16);
    if (s.compare (n) >= 0)
        return false;

    const juce::String msg = juce::String (kTag) + email;
    const juce::SHA256 h (msg.toRawUTF8(), msg.getNumBytesAsUTF8());
    m.parseString (h.toHexString(), 16);

    s.exponentModulo (e, n);
    if (s != m)
        return false;

    emailOut = email;
    return true;
}

class License
{
public:
    static License& get()
    {
        static License instance;
        return instance;
    }

    bool isValid() const noexcept { return valid.load (std::memory_order_relaxed); }

    juce::String email() const
    {
        const juce::ScopedLock sl (lock);
        return licensee;
    }

    static juce::File keyFile()
    {
        return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("SAWTCH").getChildFile ("license.key");
    }

    // relit le fichier license.key (appelable depuis n'importe quel thread hors audio)
    void reload()
    {
        juce::String mail;
        bool ok = false;
        const auto f = keyFile();
        if (f.existsAsFile() && f.getSize() < 4096)
            ok = verifyKey (f.loadFileAsString(), mail);
        set (ok, mail);
    }

    void reloadIfInvalid()
    {
        if (! isValid())
            reload();
    }

    // true si la cle est valide ; la cle est alors enregistree pour tous les plugins SAWTCH
    bool activate (const juce::String& keyText, juce::String& message)
    {
        juce::String mail;
        if (! verifyKey (keyText, mail))
        {
            message = "Invalid licence key";
            return false;
        }
        const auto f = keyFile();
        f.getParentDirectory().createDirectory();
        if (! f.replaceWithText (keyText.removeCharacters (" \t\r\n") + "\n"))
        {
            message = "Could not save the key in " + f.getFullPathName();
            return false;
        }
        set (true, mail);
        message = mail;
        return true;
    }

private:
    License() { reload(); }

    void set (bool ok, const juce::String& mail)
    {
        {
            const juce::ScopedLock sl (lock);
            licensee = ok ? mail : juce::String();
        }
        valid.store (ok, std::memory_order_relaxed);
    }

    std::atomic<bool> valid { false };
    juce::CriticalSection lock;
    juce::String licensee;
};
}  // namespace sawtchlic
