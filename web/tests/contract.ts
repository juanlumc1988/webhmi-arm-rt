// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// Test support: the API contract (docs/api/openapi.json) as validators, so that the
// mock, and later the front end, are held to the one document the daemon is held to.

import fs from 'node:fs';
import path from 'node:path';

import Ajv from 'ajv';
import type { ValidateFunction } from 'ajv';

export interface OpenApi {
  paths: Record<string, Record<string, { responses: Record<string, unknown>; operationId: string }>>;
  components: {
    schemas: Record<string, unknown>;
    responses: Record<string, { content?: Record<string, { schema: unknown }>; headers?: Record<string, unknown> }>;
    headers: Record<string, { schema: unknown }>;
  };
}

export const spec: OpenApi = JSON.parse(
  fs.readFileSync(path.join(import.meta.dirname, '..', '..', 'docs', 'api', 'openapi.json'), 'utf8'),
);

// What a schema of the document may use. Ajv would ignore a keyword it does not
// know when it is not strict, which would make the contract quietly weaker than
// it reads; this is the same list the C++ contract test's validator understands.
const ALLOWED = new Set([
  'type', 'nullable', 'properties', 'required', 'additionalProperties', 'items', 'enum',
  'minimum', 'maximum', 'minItems', 'maxItems', 'minLength', 'maxLength', '$ref', 'oneOf',
  'description', 'title', 'example', 'default', 'format', 'readOnly', 'deprecated',
]);

export function unsupportedKeywords(schema: unknown, where = '$'): string[] {
  if (schema === null || typeof schema !== 'object') {
    return [];
  }
  const found: string[] = [];
  for (const [key, value] of Object.entries(schema as Record<string, unknown>)) {
    if (!ALLOWED.has(key)) {
      found.push(`${where}: unsupported keyword '${key}'`);
    }
    if (key === 'properties') {
      for (const [name, sub] of Object.entries(value as Record<string, unknown>)) {
        found.push(...unsupportedKeywords(sub, `${where}.${name}`));
      }
    } else if (key === 'items' || key === 'additionalProperties') {
      found.push(...unsupportedKeywords(value, `${where}[${key}]`));
    } else if (key === 'oneOf' && Array.isArray(value)) {
      value.forEach((sub, i) => found.push(...unsupportedKeywords(sub, `${where}.oneOf[${i}]`)));
    }
  }
  return found;
}

const ajv = new Ajv({ strict: false, allErrors: true, validateFormats: false });
ajv.addSchema({ $id: 'openapi', components: spec.components });

/** A validator for the schema `#/components/schemas/<name>` of the document. */
export function schema(name: string): ValidateFunction {
  return ajv.compile({ $ref: `openapi#/components/schemas/${name}` });
}

/** What is wrong with `value` as that schema, as lines; empty if nothing. */
export function problems(validate: ValidateFunction, value: unknown): string[] {
  validate(value);
  return (validate.errors ?? []).map((e) => `${e.instancePath || '$'} ${e.message ?? ''}`);
}

/** The name of the schema a response of an operation refers to. */
export function schemaNameOf(response: unknown): string {
  const ref = JSON.stringify(response).match(/#\/components\/schemas\/(\w+)/);
  if (ref?.[1] === undefined) {
    throw new Error(`no schema in ${JSON.stringify(response)}`);
  }
  return ref[1];
}

// ---- the messages of the telemetry WebSocket (docs/api/telemetry-websocket.json), the same way

interface TelemetryDocument {
  components: { schemas: Record<string, { example?: unknown }> };
}

export const telemetryDocument: TelemetryDocument = JSON.parse(
  fs.readFileSync(path.join(import.meta.dirname, '..', '..', 'docs', 'api', 'telemetry-websocket.json'), 'utf8'),
);

const telemetryAjv = new Ajv({ strict: false, allErrors: true, validateFormats: false });
telemetryAjv.addSchema({ $id: 'telemetry', components: telemetryDocument.components });

/** A validator for the schema `#/components/schemas/<name>` of the telemetry document. */
export function telemetrySchema(name: string): ValidateFunction {
  return telemetryAjv.compile({ $ref: `telemetry#/components/schemas/${name}` });
}
