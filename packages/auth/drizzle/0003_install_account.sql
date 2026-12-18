CREATE TABLE "device_space_snapshot" (
	"user_id" text NOT NULL,
	"install_id" text NOT NULL,
	"device_name" text NOT NULL,
	"payload" jsonb NOT NULL,
	"updated_at" timestamp with time zone DEFAULT now() NOT NULL,
	CONSTRAINT "device_space_snapshot_user_id_install_id_pk" PRIMARY KEY("user_id","install_id")
);
--> statement-breakpoint
ALTER TABLE "cloud_install" ADD COLUMN "user_id" text;--> statement-breakpoint
ALTER TABLE "cloud_install" ADD COLUMN "linked_at" timestamp with time zone;--> statement-breakpoint
ALTER TABLE "cloud_sandbox" ADD COLUMN "previous_principal" text;--> statement-breakpoint
ALTER TABLE "cloud_sandbox" ADD COLUMN "delete_after" timestamp with time zone;--> statement-breakpoint
ALTER TABLE "device_space_snapshot" ADD CONSTRAINT "device_space_snapshot_user_id_user_id_fk" FOREIGN KEY ("user_id") REFERENCES "public"."user"("id") ON DELETE cascade ON UPDATE no action;--> statement-breakpoint
ALTER TABLE "device_space_snapshot" ADD CONSTRAINT "device_space_snapshot_install_id_cloud_install_install_id_fk" FOREIGN KEY ("install_id") REFERENCES "public"."cloud_install"("install_id") ON DELETE cascade ON UPDATE no action;--> statement-breakpoint
CREATE INDEX "device_space_snapshot_updated_at_idx" ON "device_space_snapshot" USING btree ("updated_at");--> statement-breakpoint
ALTER TABLE "cloud_install" ADD CONSTRAINT "cloud_install_user_id_user_id_fk" FOREIGN KEY ("user_id") REFERENCES "public"."user"("id") ON DELETE set null ON UPDATE no action;--> statement-breakpoint
CREATE INDEX "cloud_install_user_id_idx" ON "cloud_install" USING btree ("user_id");