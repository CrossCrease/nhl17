using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Security;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Web.Script.Serialization;

namespace CrossCrease.Nhl17
{
    static partial class Program
    {
        const string SettingsRoute = "/crosscrease/nhl17/CUSA04326/1.08/settings";
        const int SettingsLimit = 8192;
        static readonly string[] SliderKeys = {
            "_PLAYER_SPEED_HUMAN", "_PLAYER_SPEED_CPU",
            "AccelerationLevel", "AccelerationLevelCPU",
            "_PLAYER_AGILITY_HUMAN", "_PLAYER_AGILITY_CPU",
            "FatigueLevel", "FatigueEffectLevelCPU",
            "FatigueRecoveryLevel", "FatigueRecoveryLevelCPU",
            "_SKATING_PENALTY_HUMAN", "_SKATING_PENALTY_CPU",
            "_BACK_SKATING_PENALTY", "_HUSTLE_EFFECT",
            "WristShotAccuracyLevel", "WristShotAccuracyLevelCPU",
            "WristShotPowerLevel", "WristShotPowerLevelCPU",
            "SlapShotAccuracyLevel", "SlapShotAccuracyLevelCPU",
            "SlapShotPowerLevel", "SlapShotPowerLevelCPU",
            "OneTimerAccuracyLevel", "OneTimerAccuracyLevelCPU",
            "PassAssistLevel", "_PASS_SPEED_MIN",
            "PassSpeedLevel", "SaucerPassSpeedLevel",
            "PassAccuracyLevel", "PassAccuracyLevelCPU",
            "PassInterceptionLevel", "PassInterceptionLevelCPU",
            "PassReceptionLevel", "PassReceptionLevelCPU",
            "_PASS_RECEPTION_REACTION_HUMAN", "_PASS_RECEPTION_REACTION_CPU",
            "_PASS_RECEPTION_PUCK_CONTROL_EFFECT_HUMAN", "_PASS_RECEPTION_PUCK_CONTROL_EFFECT_CPU",
            "_PASS_RECEPTION_PUCK_SPEED_EFFECT_HUMAN", "_PASS_RECEPTION_PUCK_SPEED_EFFECT_CPU",
            "_PASS_RECEPTION_PICKUP_TYPE_EFFECT_HUMAN", "_PASS_RECEPTION_PICKUP_TYPE_EFFECT_CPU",
            "_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_HUMAN", "_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_CPU",
            "GoalieReactionLevel", "GoalieReactionLevelCPU",
            "_GOALIE_CROSS_CREASE_REACTION_HUMAN", "_GOALIE_CROSS_CREASE_REACTION_CPU",
            "_GOALIE_DEFLECTION_REACTION_HUMAN", "_GOALIE_DEFLECTION_REACTION_CPU",
            "GoalieScreenEffectLevel", "GoalieScreenEffectLevelCPU",
            "_GOALIE_SCREEN_PERSISTENCE_HUMAN", "_GOALIE_SCREEN_PERSISTENCE_CPU",
            "GoaliePassFrequencyLevel", "GoalieCoverPuckFrequencyLevel",
        };

        static string SettingsHash(byte[] bytes)
        {
            using (var hash = SHA256.Create())
                return BitConverter.ToString(hash.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
        }

        static int ValidateSettings(byte[] bytes)
        {
            var json = new JavaScriptSerializer { MaxJsonLength = SettingsLimit, RecursionLimit = 4 };
            var doc = json.Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
            if (doc.Count != 6 || !Equals(doc["schema"], 1) || !Equals(doc["game"], "nhl17") ||
                !Equals(doc["title"], "CUSA04326") || !Equals(doc["version"], "1.08") ||
                !(doc["generation"] is int) || (int)doc["generation"] < 1)
                throw new InvalidDataException();
            var values = (Dictionary<string, object>)doc["values"];
            if (values.Count != SliderKeys.Length) throw new InvalidDataException();
            foreach (string key in SliderKeys)
            {
                object value;
                if (!values.TryGetValue(key, out value) || !(value is int) ||
                    (int)value < 0 || (int)value > (key == "_HUSTLE_EFFECT" ? 1 : 100))
                    throw new InvalidDataException();
            }
            if ((int)values["_PASS_SPEED_MIN"] > (int)values["PassSpeedLevel"])
                throw new InvalidDataException();
            return (int)doc["generation"];
        }

        static void RefreshSettings(Uri endpoint, string identity, X509Certificate2 ca, string path)
        {
            var request = (HttpWebRequest)WebRequest.Create(endpoint);
            request.Host = identity;
            request.AllowAutoRedirect = false;
            request.Proxy = null;
            request.KeepAlive = false;
            request.Timeout = request.ReadWriteTimeout = 5000;
            request.ServerCertificateValidationCallback = (sender, certificate, chain, errors) =>
                (errors & ~SslPolicyErrors.RemoteCertificateChainErrors) == 0 && IssuedBy(certificate, ca);
            if (File.Exists(path) && new FileInfo(path).Length <= SettingsLimit)
                request.Headers[HttpRequestHeader.IfNoneMatch] = "\"" + SettingsHash(File.ReadAllBytes(path)) + "\"";

            using (var response = (HttpWebResponse)request.GetResponse())
            {
                if (response.StatusCode == HttpStatusCode.NotModified) return;
                if (response.StatusCode == HttpStatusCode.NoContent)
                {
                    if (File.Exists(path)) File.Delete(path);
                    return;
                }
                if (response.StatusCode != HttpStatusCode.OK || response.ContentLength < 1 ||
                    response.ContentLength > SettingsLimit || response.ContentType != "application/json")
                    throw new InvalidDataException();
                byte[] bytes;
                using (var reader = new BinaryReader(response.GetResponseStream()))
                    bytes = reader.ReadBytes((int)response.ContentLength);
                if (bytes.Length != response.ContentLength || response.Headers["ETag"] != "\"" + SettingsHash(bytes) + "\"")
                    throw new InvalidDataException();
                int generation = ValidateSettings(bytes);
                Directory.CreateDirectory(Path.GetDirectoryName(path));
                string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
                try
                {
                    File.WriteAllBytes(temp, bytes);
                    if (File.Exists(path)) File.Replace(temp, path, null);
                    else File.Move(temp, path);
                }
                finally { if (File.Exists(temp)) File.Delete(temp); }
                Log("Downloaded CrossCrease settings #" + generation + " for NHL 17 1.08.");
            }
        }

        static void WatchSettings(Process process, string address, string identity, string certificate, string data)
        {
            try
            {
                var endpoint = new Uri(address + SettingsRoute);
                if (endpoint.Scheme != "https" || String.IsNullOrEmpty(identity)) return;
                ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
                string server = SettingsHash(Utf8.GetBytes(endpoint.AbsoluteUri));
                string path = Path.Combine(data, "online-settings", "nhl17", "CUSA04326", "1.08", server + ".json");
                while (!process.HasExited)
                {
                    process.Refresh();
                    string title = process.MainWindowTitle;
                    if (title.StartsWith("CrossCrease/nhl17 v.", StringComparison.Ordinal) &&
                        title.Contains(" | CUSA04326 - ") && title.Contains("<01.08>")) break;
                    if (process.WaitForExit(1000)) return;
                }
                using (var ca = new X509Certificate2(certificate))
                {
                    bool warned = false;
                    while (!process.HasExited)
                    {
                        try
                        {
                            RefreshSettings(endpoint, identity, ca, path);
                            warned = false;
                        }
                        catch (WebException e)
                        {
                            using (var reply = e.Response as HttpWebResponse)
                            {
                                if (reply != null && reply.StatusCode == HttpStatusCode.NotFound) return;
                                if (reply != null && reply.StatusCode == HttpStatusCode.NotModified) warned = false;
                                else
                                {
                                    if (!warned) Log("Settings download unavailable (" + e.Status + "). Will retry.");
                                    warned = true;
                                }
                            }
                        }
                        catch (Exception)
                        {
                            if (!warned) Log("Could not validate or cache online settings. Will retry.");
                            warned = true;
                        }
                        if (process.WaitForExit(30000)) return;
                    }
                }
            }
            catch (Exception) { Log("Online settings check unavailable."); }
        }
    }
}
