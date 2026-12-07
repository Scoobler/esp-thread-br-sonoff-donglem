const sensitiveKey = /password|credential|backup|payload|content|dataset|tlv|ssid|network_key|network_name|extended_pan_id|pan_id|secret|token|cookie|auth/i;

export function redactSensitiveData(value, key = '', inheritedSensitive = false) {
  // Structural flags describe whether a section/capability was selected or
  // present. They carry no secret value, even when their key contains
  // "backup" or "dataset".
  if (value === null || typeof value === 'boolean') return value;
  const sensitive = inheritedSensitive || sensitiveKey.test(key);
  if (Array.isArray(value)) return sensitive ? '[REDACTED]' : value.map((entry) => redactSensitiveData(entry, key));
  if (value && typeof value === 'object') {
    if (sensitive && !Object.values(value).some((child) => child === null || typeof child === 'boolean')) return '[REDACTED]';
    return Object.fromEntries(Object.entries(value).map(([name, child]) => [name, redactSensitiveData(child, name, sensitive)]));
  }
  return sensitive ? '[REDACTED]' : value;
}
