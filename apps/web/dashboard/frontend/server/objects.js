import { DeleteObjectCommand, GetObjectCommand, NoSuchKey, PutObjectCommand, S3Client } from "@aws-sdk/client-s3";
let client;
export function objectStoreReady() {
    return Boolean(process.env.S3_BUCKET?.trim() &&
        process.env.AWS_REGION?.trim() &&
        process.env.AWS_ACCESS_KEY_ID?.trim() &&
        process.env.AWS_SECRET_ACCESS_KEY?.trim());
}
function bucket() {
    const name = process.env.S3_BUCKET?.trim();
    const region = process.env.AWS_REGION?.trim();
    if (!name || !region || !process.env.AWS_ACCESS_KEY_ID?.trim() || !process.env.AWS_SECRET_ACCESS_KEY?.trim()) {
        throw new Error("S3 is not configured.");
    }
    return { name, region };
}
function s3() {
    const { region } = bucket();
    client ??= new S3Client({ region });
    return client;
}
export async function putObject(key, body, contentType) {
    const { name } = bucket();
    await s3().send(new PutObjectCommand({
        Bucket: name,
        Key: key,
        Body: body,
        ContentType: contentType,
    }));
}
export async function readObject(key) {
    const { name } = bucket();
    try {
        const result = await s3().send(new GetObjectCommand({ Bucket: name, Key: key }));
        const bytes = await result.Body?.transformToByteArray();
        if (!bytes) {
            return null;
        }
        return {
            body: Buffer.from(bytes),
            contentType: result.ContentType ?? "application/octet-stream",
        };
    }
    catch (error) {
        if (error instanceof NoSuchKey || (error instanceof Error && error.name === "NoSuchKey")) {
            return null;
        }
        throw error;
    }
}
export async function deleteObject(key) {
    const { name } = bucket();
    await s3().send(new DeleteObjectCommand({ Bucket: name, Key: key }));
}
